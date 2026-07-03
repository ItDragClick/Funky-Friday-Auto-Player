#include <iostream>
#include <string>
#include <thread>
#include <chrono>
#include <vector>
#include <memory>
#include <mutex>
#include <atomic>
#include <cstring>
#include <sstream>
#include <fstream>
#include <filesystem>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#include <X11/Xatom.h>
#include <X11/extensions/Xcomposite.h>

#include "imgui.h"
#include "backends/imgui_impl_glfw.h"
#include "backends/imgui_impl_opengl3.h"
#include <GLFW/glfw3.h>

using namespace std;
namespace fs = std::filesystem;

// ─────────────────────────────────────────────
//  GLOBAL SETTINGS
// ─────────────────────────────────────────────
struct GlobalSettings {
    atomic<int>  whiteThreshold{200};
    atomic<int>  tailMin{100};
    atomic<int>  tailMax{210};
    atomic<int>  pressWhiteReq{10};
    atomic<int>  holdTailReq{8};
    atomic<int>  spamCooldownMs{50};
    atomic<int>  keyTapDelayMs{8};
    atomic<int>  darkFramesToRelease{8};
    atomic<int>  holdAbove{200};
    atomic<int>  holdBelow{80};
    atomic<int>  pressScanWidth{20};
    atomic<int>  holdScanWidth{30};
    atomic<bool> masterActive{false};
};
GlobalSettings g_Settings;

// ─────────────────────────────────────────────
//  LANE LOG
// ─────────────────────────────────────────────
struct LaneLog {
    struct Entry { string text; int type; };
    vector<Entry> lines;
    mutex mtx;
    bool autoScroll = true;
    void add(const string& s, int t = 0) {
        lock_guard<mutex> lk(mtx);
        auto now = chrono::system_clock::now();
        time_t tt = chrono::system_clock::to_time_t(now);
        struct tm* tm_info = localtime(&tt);
        char ts[16]; strftime(ts, sizeof(ts), "%H:%M:%S", tm_info);
        lines.push_back({"[" + string(ts) + "] " + s, t});
        if (lines.size() > 300) lines.erase(lines.begin());
    }
    void clear() { lock_guard<mutex> lk(mtx); lines.clear(); }
};

// ─────────────────────────────────────────────
//  LANE CONFIG  (heap-allocated, vector of unique_ptr)
// ─────────────────────────────────────────────
struct LaneConfig {
    char  keyStr[4] = "d";
    int   x         = 698;
    int   y         = 988;
    bool  enabled   = true;

    atomic<bool> running{false};
    atomic<bool> shouldStop{false};
    atomic<bool> isHolding{false};
    atomic<bool> isActive{false};
    atomic<int>  pressWhitePx{0};
    atomic<int>  holdTailPx{0};
    atomic<int>  holdWhitePx{0};
    string       stateStr = "idle";
    mutex        stateMtx;

    LaneLog  log;
    thread   botThread;

    Display* dpy           = nullptr;
    KeyCode  keycode        = 0;
    Window   pressOverlay   = 0;
    Window   holdOverlay    = 0;
    Window   captureTarget  = 0;
    int      screenW        = 0;
    int      screenH        = 0;

    // Non-copyable due to atomics/mutex/thread
    LaneConfig() = default;
    LaneConfig(const LaneConfig&) = delete;
    LaneConfig& operator=(const LaneConfig&) = delete;
};

// Global lane list — protected by g_LanesMtx for add/remove
// Bot threads hold a raw pointer (safe as long as we stop them before removal)
static vector<unique_ptr<LaneConfig>> g_Lanes;
static mutex g_LanesMtx;

// ─────────────────────────────────────────────
//  X11 HELPERS
// ─────────────────────────────────────────────
static int x_err_handler(Display*, XErrorEvent*) { return 0; }

static void winColor(Display* dpy, Window win, const char* c) {
    if (!dpy || !win) return;
    XColor col, exact;
    Colormap cmap = DefaultColormap(dpy, DefaultScreen(dpy));
    if (XAllocNamedColor(dpy, cmap, c, &col, &exact)) {
        XSetWindowBackground(dpy, win, col.pixel);
        XClearWindow(dpy, win);
        XFlush(dpy);
    }
}
static void forceKeyUp(Display* dpy, KeyCode kc) {
    XTestFakeKeyEvent(dpy, kc, False, CurrentTime); XFlush(dpy);
    this_thread::sleep_for(chrono::milliseconds(5));
    XTestFakeKeyEvent(dpy, kc, False, CurrentTime); XFlush(dpy);
}
static Window makeOverlay(Display* dpy, Window root, int x, int y, int w, int h) {
    XSetWindowAttributes attrs; attrs.override_redirect = True;
    Window win = XCreateWindow(dpy, root, x, y, w, h, 0,
        CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect, &attrs);
    Atom wms  = XInternAtom(dpy, "_NET_WM_STATE", False);
    Atom wmsA = XInternAtom(dpy, "_NET_WM_STATE_ABOVE", False);
    XChangeProperty(dpy, win, wms, XA_ATOM, 32, PropModeReplace, (unsigned char*)&wmsA, 1);
    XMapWindow(dpy, win); XFlush(dpy);
    return win;
}
static XImage* safeGetImage(Display* dpy, Window tgt, int x, int y, int w, int h, int sw, int sh) {
    if (x<0){w+=x;x=0;} if (y<0){h+=y;y=0;}
    if (x+w>sw) w=sw-x; if (y+h>sh) h=sh-y;
    if (w<=0||h<=0) return nullptr;
    return XGetImage(dpy, tgt, x, y, w, h, AllPlanes, ZPixmap);
}
static void countPixels(XImage* img, int wt, int tmin, int tmax, int& wo, int& to_) {
    wo = to_ = 0; if (!img) return;
    for (int r=0;r<img->height;r++) for (int c=0;c<img->width;c++) {
        unsigned long px = XGetPixel(img,c,r);
        int R=(px>>16)&0xFF,G=(px>>8)&0xFF,B=px&0xFF;
        if (R>wt&&G>wt&&B>wt) wo++;
        else if (R>tmin&&G>tmin&&B>tmin&&R<tmax&&G<tmax&&B<tmax) to_++;
    }
}

// ─────────────────────────────────────────────
//  BOT THREAD
// ─────────────────────────────────────────────
void botThreadFunc(LaneConfig* lane) {
    lane->log.add("Thread started.", 0);
    Display* dpy = XOpenDisplay(NULL);
    if (!dpy) { lane->log.add("ERROR: Cannot open display.", 4); lane->running=false; return; }
    lane->dpy = dpy;
    XSetErrorHandler(x_err_handler);

    int scr = DefaultScreen(dpy);
    lane->screenW = DisplayWidth(dpy, scr);
    lane->screenH = DisplayHeight(dpy, scr);
    Window root = DefaultRootWindow(dpy);

    // Capture target detection
    {
        XImage* t = XGetImage(dpy, root, lane->x, lane->y, 2, 2, AllPlanes, ZPixmap);
        if (t) { XDestroyImage(t); lane->captureTarget=root; lane->log.add("Capture: root OK.",0); }
        else {
            int ce1,ce2;
            if (XCompositeQueryExtension(dpy,&ce1,&ce2)) {
                Window ov = XCompositeGetOverlayWindow(dpy, root);
                if (ov) { lane->captureTarget=ov; lane->log.add("Capture: Xcomposite overlay.",0); }
                else    { lane->captureTarget=root; lane->log.add("Capture: composite failed.",4); }
            } else {
                lane->captureTarget=root;
                lane->log.add("WARNING: XGetImage failed. Try X11 session.",4);
            }
        }
    }

    int pressW = g_Settings.pressScanWidth.load();
    int holdW  = g_Settings.holdScanWidth.load();
    int above  = g_Settings.holdAbove.load();
    int below  = g_Settings.holdBelow.load();

    int pressTop = max(0, lane->y - 30);
    int pressH   = 30;
    int pressX   = max(0, lane->x - pressW/2);
    int holdTop  = max(0, lane->y - above);
    int holdH    = above - below;
    int holdX    = max(0, lane->x - holdW/2);

    lane->pressOverlay = makeOverlay(dpy,root,pressX-6,pressTop,4,pressH);
    lane->holdOverlay  = makeOverlay(dpy,root,holdX-6, holdTop, 4,holdH);
    winColor(dpy,lane->pressOverlay,"gray");
    winColor(dpy,lane->holdOverlay, "gray");

    KeySym ks = XStringToKeysym(lane->keyStr);
    lane->keycode = XKeysymToKeycode(dpy, ks);
    KeyCode f8kc  = XKeysymToKeycode(dpy, XStringToKeysym("F8"));

    lane->log.add(string("Key:")+lane->keyStr+"  press y="+to_string(pressTop)+" hold y="+to_string(holdTop),0);
    lane->log.add("PAUSED — F8 in-game to toggle.",0);

    bool isHolding=false, isActive=false, f8Prev=false;
    string prevLogged="";
    int darkFrames=0;
    auto lastPress = chrono::steady_clock::now();

    while (!lane->shouldStop.load()) {
        char kb[32]; XQueryKeymap(dpy,kb);
        bool f8now = (kb[f8kc/8]&(1<<(f8kc%8)))!=0;
        if (f8now && !f8Prev) {
            isActive = !isActive;
            if (isActive) {
                forceKeyUp(dpy,lane->keycode);
                isHolding=false; darkFrames=0;
                lane->log.add("RESUMED — test tap...",0);
                this_thread::sleep_for(chrono::milliseconds(100));
                XTestFakeKeyEvent(dpy,lane->keycode,True, CurrentTime); XFlush(dpy);
                this_thread::sleep_for(chrono::milliseconds(30));
                XTestFakeKeyEvent(dpy,lane->keycode,False,CurrentTime); XFlush(dpy);
                lane->log.add("Bot active.",0);
                winColor(dpy,lane->pressOverlay,"blue");
                winColor(dpy,lane->holdOverlay, "yellow");
            } else {
                forceKeyUp(dpy,lane->keycode);
                isHolding=false; darkFrames=0;
                lane->log.add("PAUSED.",0);
                winColor(dpy,lane->pressOverlay,"gray");
                winColor(dpy,lane->holdOverlay, "gray");
            }
        }
        f8Prev=f8now; lane->isActive.store(isActive);
        if (!isActive) { this_thread::sleep_for(chrono::milliseconds(50)); continue; }

        int wt=g_Settings.whiteThreshold.load(), tmin=g_Settings.tailMin.load();
        int tmax=g_Settings.tailMax.load(), pwr=g_Settings.pressWhiteReq.load();
        int htr=g_Settings.holdTailReq.load(), spam=g_Settings.spamCooldownMs.load();
        int tapd=g_Settings.keyTapDelayMs.load(), dfr=g_Settings.darkFramesToRelease.load();

        XImage* pi=safeGetImage(dpy,lane->captureTarget,pressX,pressTop,pressW,pressH,lane->screenW,lane->screenH);
        int pw=0,pt=0; if(pi){countPixels(pi,wt,tmin,tmax,pw,pt);XDestroyImage(pi);}
        lane->pressWhitePx.store(pw);

        XImage* hi=safeGetImage(dpy,lane->captureTarget,holdX,holdTop,holdW,holdH,lane->screenW,lane->screenH);
        int hw=0,ht=0; if(hi){countPixels(hi,wt,tmin,tmax,hw,ht);XDestroyImage(hi);}
        lane->holdWhitePx.store(hw); lane->holdTailPx.store(ht);

        bool pressHit=(pw>=pwr), holdHit=(hw>=pwr)||(ht>=htr);
        if (!holdHit) darkFrames++; else darkFrames=0;
        bool trulyDark=(darkFrames>=dfr);

        string st=string(pressHit?"PRESS_HIT ":"PRESS_DARK ")+(holdHit?"HOLD_CONTENT":"HOLD_DARK");
        if (st!=prevLogged) {
            lane->log.add(st+"  pw="+to_string(pw)+" ht="+to_string(ht)+"/"+to_string(hw),0);
            prevLogged=st;
            lock_guard<mutex> lk(lane->stateMtx); lane->stateStr=st;
        }

        auto now=chrono::steady_clock::now();
        if (!isHolding) {
            if (pressHit) {
                isHolding=true; darkFrames=0;
                winColor(dpy,lane->pressOverlay,"red");
                XTestFakeKeyEvent(dpy,lane->keycode,True,CurrentTime); XFlush(dpy);
                lastPress=now; lane->log.add(">>> PRESS+HOLD",1); lane->isHolding.store(true);
            }
        } else {
            // Only release when BOTH press and hold zones are dark (trulyDark).
            // If holdHit is still active, the tail is still passing — keep holding.
            if (!pressHit && !holdHit && trulyDark) {
                isHolding=false; darkFrames=0;
                winColor(dpy,lane->pressOverlay,"blue");
                forceKeyUp(dpy,lane->keycode);
                lane->log.add(">>> RELEASE",2); lane->isHolding.store(false);
            } else if (pressHit) {
                // New note head arrived while already holding — retap for it.
                auto ms=chrono::duration_cast<chrono::milliseconds>(now-lastPress).count();
                if (ms>spam) {
                    winColor(dpy,lane->pressOverlay,"green");
                    lane->log.add(">>> RETAP ("+to_string(ms)+"ms)",3);
                    forceKeyUp(dpy,lane->keycode);
                    this_thread::sleep_for(chrono::milliseconds(tapd));
                    XTestFakeKeyEvent(dpy,lane->keycode,True,CurrentTime); XFlush(dpy);
                    lastPress=chrono::steady_clock::now();
                    winColor(dpy,lane->pressOverlay,"red");
                }
            }
        }
        this_thread::sleep_for(chrono::milliseconds(1));
    }

    forceKeyUp(dpy,lane->keycode);
    if (lane->pressOverlay){XDestroyWindow(dpy,lane->pressOverlay);lane->pressOverlay=0;}
    if (lane->holdOverlay) {XDestroyWindow(dpy,lane->holdOverlay); lane->holdOverlay=0;}
    XFlush(dpy); XCloseDisplay(dpy);
    lane->dpy=nullptr; lane->running.store(false);
    lane->isHolding.store(false); lane->isActive.store(false);
    lane->log.add("Thread stopped.",0);
}

// ─────────────────────────────────────────────
//  LANE MANAGEMENT
// ─────────────────────────────────────────────
void startLane(LaneConfig* l) {
    if (l->running.load()) return;
    l->shouldStop.store(false); l->running.store(true); l->log.clear();
    l->botThread = thread(botThreadFunc, l);
}
void stopLane(LaneConfig* l) {
    if (!l->running.load()) return;
    l->shouldStop.store(true);
    if (l->botThread.joinable()) l->botThread.join();
}
void startAll() {
    lock_guard<mutex> lk(g_LanesMtx);
    for (auto& l : g_Lanes) if (l->enabled) startLane(l.get());
    g_Settings.masterActive.store(true);
}
void stopAll() {
    lock_guard<mutex> lk(g_LanesMtx);
    for (auto& l : g_Lanes) stopLane(l.get());
    g_Settings.masterActive.store(false);
}
void addLane() {
    lock_guard<mutex> lk(g_LanesMtx);
    auto nl = make_unique<LaneConfig>();
    // Sensible default: step X by 184 from last lane
    if (!g_Lanes.empty()) {
        nl->x = g_Lanes.back()->x + 184;
        nl->y = g_Lanes.back()->y;
    }
    g_Lanes.push_back(move(nl));
}
// Returns true if removed (stops the lane first)
bool removeLane(int idx) {
    lock_guard<mutex> lk(g_LanesMtx);
    if (idx < 0 || idx >= (int)g_Lanes.size()) return false;
    stopLane(g_Lanes[idx].get());
    g_Lanes.erase(g_Lanes.begin() + idx);
    return true;
}

// ─────────────────────────────────────────────
//  CONFIG SAVE / LOAD  (simple INI-style text)
// ─────────────────────────────────────────────
const string CONFIG_PATH = "rhythmbot.cfg";

void saveConfig(const string& path = CONFIG_PATH) {
    ofstream f(path);
    if (!f) return;
    // Global settings
    f << "[settings]\n";
    f << "whiteThreshold="     << g_Settings.whiteThreshold.load()     << "\n";
    f << "tailMin="            << g_Settings.tailMin.load()            << "\n";
    f << "tailMax="            << g_Settings.tailMax.load()            << "\n";
    f << "pressWhiteReq="      << g_Settings.pressWhiteReq.load()      << "\n";
    f << "holdTailReq="        << g_Settings.holdTailReq.load()        << "\n";
    f << "spamCooldownMs="     << g_Settings.spamCooldownMs.load()     << "\n";
    f << "keyTapDelayMs="      << g_Settings.keyTapDelayMs.load()      << "\n";
    f << "darkFramesToRelease="<< g_Settings.darkFramesToRelease.load()<< "\n";
    f << "holdAbove="          << g_Settings.holdAbove.load()          << "\n";
    f << "holdBelow="          << g_Settings.holdBelow.load()          << "\n";
    f << "pressScanWidth="     << g_Settings.pressScanWidth.load()     << "\n";
    f << "holdScanWidth="      << g_Settings.holdScanWidth.load()      << "\n";
    f << "\n";
    // Lanes
    lock_guard<mutex> lk(g_LanesMtx);
    for (int i = 0; i < (int)g_Lanes.size(); i++) {
        f << "[lane" << i << "]\n";
        f << "key="     << g_Lanes[i]->keyStr  << "\n";
        f << "x="       << g_Lanes[i]->x       << "\n";
        f << "y="       << g_Lanes[i]->y       << "\n";
        f << "enabled=" << (g_Lanes[i]->enabled ? 1 : 0) << "\n";
        f << "\n";
    }
}

void loadConfig(const string& path = CONFIG_PATH) {
    ifstream f(path);
    if (!f) return;

    // Stop all running bots before modifying lanes
    stopAll();
    { lock_guard<mutex> lk(g_LanesMtx); g_Lanes.clear(); }

    string line, section;
    // Temp lane data
    struct TmpLane { string key="d"; int x=698,y=988; bool enabled=true; };
    vector<TmpLane> tmpLanes;
    TmpLane cur;

    auto flushLane = [&]() {
        if (section.substr(0,4)=="lane") {
            auto nl = make_unique<LaneConfig>();
            strncpy(nl->keyStr, cur.key.c_str(), 3); nl->keyStr[3]='\0';
            nl->x=cur.x; nl->y=cur.y; nl->enabled=cur.enabled;
            lock_guard<mutex> lk(g_LanesMtx);
            g_Lanes.push_back(move(nl));
            cur = TmpLane{};
        }
    };

    while (getline(f, line)) {
        if (line.empty() || line[0]==';' || line[0]=='#') continue;
        if (line[0]=='[') {
            flushLane();
            section = line.substr(1, line.find(']')-1);
            continue;
        }
        auto eq = line.find('=');
        if (eq==string::npos) continue;
        string k = line.substr(0,eq), v = line.substr(eq+1);
        int iv = 0; try { iv=stoi(v); } catch(...) {}

        if (section=="settings") {
            if      (k=="whiteThreshold")      g_Settings.whiteThreshold.store(iv);
            else if (k=="tailMin")             g_Settings.tailMin.store(iv);
            else if (k=="tailMax")             g_Settings.tailMax.store(iv);
            else if (k=="pressWhiteReq")       g_Settings.pressWhiteReq.store(iv);
            else if (k=="holdTailReq")         g_Settings.holdTailReq.store(iv);
            else if (k=="spamCooldownMs")      g_Settings.spamCooldownMs.store(iv);
            else if (k=="keyTapDelayMs")       g_Settings.keyTapDelayMs.store(iv);
            else if (k=="darkFramesToRelease") g_Settings.darkFramesToRelease.store(iv);
            else if (k=="holdAbove")           g_Settings.holdAbove.store(iv);
            else if (k=="holdBelow")           g_Settings.holdBelow.store(iv);
            else if (k=="pressScanWidth")      g_Settings.pressScanWidth.store(iv);
            else if (k=="holdScanWidth")       g_Settings.holdScanWidth.store(iv);
        } else if (section.substr(0,4)=="lane") {
            if      (k=="key")     cur.key=v;
            else if (k=="x")       cur.x=iv;
            else if (k=="y")       cur.y=iv;
            else if (k=="enabled") cur.enabled=(iv!=0);
        }
    }
    flushLane(); // flush last lane

    // If nothing loaded, add defaults
    lock_guard<mutex> lk(g_LanesMtx);
    if (g_Lanes.empty()) {
        const char* keys[]={"d","f","j","k"};
        int xs[]={698,882,1064,1250};
        for (int i=0;i<4;i++) {
            auto nl=make_unique<LaneConfig>();
            strcpy(nl->keyStr,keys[i]); nl->x=xs[i]; nl->y=988;
            g_Lanes.push_back(move(nl));
        }
    }
}

// Named preset save/load
void savePreset(const string& name) {
    saveConfig("preset_" + name + ".cfg");
}
bool loadPreset(const string& name) {
    string path = "preset_" + name + ".cfg";
    if (!fs::exists(path)) return false;
    loadConfig(path);
    return true;
}
vector<string> listPresets() {
    vector<string> out;
    for (auto& e : fs::directory_iterator(".")) {
        string fn = e.path().filename().string();
        if (fn.substr(0,7)=="preset_" && fn.size()>11 &&
            fn.substr(fn.size()-4)==".cfg")
            out.push_back(fn.substr(7, fn.size()-11));
    }
    return out;
}

// ─────────────────────────────────────────────
//  IMGUI HELPERS
// ─────────────────────────────────────────────
static void HelpMarker(const char* desc) {
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(350.f);
        ImGui::TextUnformatted(desc);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}
static bool DragIntRow(const char* label, atomic<int>& val, int step, int mn, int mx, const char* help=nullptr) {
    int v=val.load();
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(label);
    if (help){ImGui::SameLine();HelpMarker(help);}
    ImGui::TableSetColumnIndex(1);
    ImGui::PushID(label); ImGui::SetNextItemWidth(-1);
    if (ImGui::DragInt("##v",&v,(float)step,mn,mx)){val.store(v);ImGui::PopID();return true;}
    ImGui::PopID(); return false;
}
static void StatusDot(bool active, bool holding) {
    ImVec2 p=ImGui::GetCursorScreenPos(); float r=6.f;
    ImU32 col = holding     ? IM_COL32(52,211,153,255)
              : active      ? IM_COL32(56,189,248,255)
                            : IM_COL32(71,85,105,255);
    ImGui::GetWindowDrawList()->AddCircleFilled({p.x+r,p.y+r+2},r,col);
    ImGui::Dummy({r*2+6,r*2});
}

// ─────────────────────────────────────────────
//  MAIN
// ─────────────────────────────────────────────
int main() {
    // Load config (creates defaults if none)
    loadConfig();

    if (!glfwInit()) return 1;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR,3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR,3);
    glfwWindowHint(GLFW_OPENGL_PROFILE,GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_RESIZABLE,GLFW_TRUE);

    GLFWwindow* win = glfwCreateWindow(920,660,"RhythmBot Control",nullptr,nullptr);
    if (!win){glfwTerminate();return 1;}
    glfwMakeContextCurrent(win); glfwSwapInterval(1);

    IMGUI_CHECKVERSION(); ImGui::CreateContext();
    ImGuiIO& io=ImGui::GetIO(); io.ConfigFlags|=ImGuiConfigFlags_NavEnableKeyboard;

    ImGui::StyleColorsDark();
    ImGuiStyle& style=ImGui::GetStyle();
    style.WindowRounding=8.f; style.ChildRounding=6.f; style.FrameRounding=6.f;
    style.GrabRounding=4.f;   style.PopupRounding=6.f; style.TabRounding=6.f;
    style.FramePadding={8,5}; style.ItemSpacing={8,6};
    style.WindowPadding={14,14}; style.ScrollbarSize=10.f;

    ImVec4* C=style.Colors;
    C[ImGuiCol_WindowBg]         ={0.06f,0.06f,0.10f,1.f};
    C[ImGuiCol_ChildBg]          ={0.08f,0.08f,0.14f,1.f};
    C[ImGuiCol_PopupBg]          ={0.09f,0.09f,0.15f,1.f};
    C[ImGuiCol_Border]           ={0.25f,0.25f,0.45f,0.4f};
    C[ImGuiCol_FrameBg]          ={0.10f,0.10f,0.20f,1.f};
    C[ImGuiCol_FrameBgHovered]   ={0.15f,0.15f,0.30f,1.f};
    C[ImGuiCol_FrameBgActive]    ={0.20f,0.18f,0.40f,1.f};
    C[ImGuiCol_TitleBgActive]    ={0.10f,0.08f,0.22f,1.f};
    C[ImGuiCol_ScrollbarGrab]    ={0.20f,0.20f,0.40f,1.f};
    C[ImGuiCol_ScrollbarGrabHovered]={0.28f,0.26f,0.52f,1.f};
    C[ImGuiCol_CheckMark]        ={0.60f,0.55f,1.00f,1.f};
    C[ImGuiCol_SliderGrab]       ={0.52f,0.45f,0.95f,1.f};
    C[ImGuiCol_SliderGrabActive] ={0.70f,0.62f,1.00f,1.f};
    C[ImGuiCol_Button]           ={0.20f,0.18f,0.40f,1.f};
    C[ImGuiCol_ButtonHovered]    ={0.32f,0.28f,0.62f,1.f};
    C[ImGuiCol_ButtonActive]     ={0.42f,0.36f,0.80f,1.f};
    C[ImGuiCol_Header]           ={0.22f,0.20f,0.44f,1.f};
    C[ImGuiCol_HeaderHovered]    ={0.30f,0.26f,0.58f,1.f};
    C[ImGuiCol_Tab]              ={0.12f,0.10f,0.24f,1.f};
    C[ImGuiCol_TabHovered]       ={0.35f,0.30f,0.65f,1.f};
    C[ImGuiCol_TabActive]        ={0.25f,0.22f,0.52f,1.f};
    C[ImGuiCol_Separator]        ={0.20f,0.20f,0.40f,0.5f};
    C[ImGuiCol_Text]             ={0.88f,0.90f,0.95f,1.f};
    C[ImGuiCol_TextDisabled]     ={0.40f,0.42f,0.55f,1.f};
    C[ImGuiCol_PlotHistogram]    ={0.52f,0.45f,0.95f,1.f};
    C[ImGuiCol_PlotHistogramHovered]={0.70f,0.62f,1.00f,1.f};

    ImGui_ImplGlfw_InitForOpenGL(win,true);
    ImGui_ImplOpenGL3_Init("#version 330");
    io.Fonts->AddFontDefault();

    const ImVec4 COL_INFO   ={0.55f,0.60f,0.70f,1.f};
    const ImVec4 COL_PRESS  ={0.20f,0.83f,0.60f,1.f};
    const ImVec4 COL_RELEASE={0.22f,0.74f,0.95f,1.f};
    const ImVec4 COL_RETAP  ={0.98f,0.75f,0.14f,1.f};
    const ImVec4 COL_ERROR  ={0.97f,0.44f,0.44f,1.f};
    const ImVec4 COL_ACCENT ={0.67f,0.60f,1.00f,1.f};

    // UI state
    static char presetNameBuf[64] = "default";
    static char saveNameBuf[64]   = "default";
    static string statusMsg       = "";
    static float  statusTimer     = 0.f;
    int removePending = -1; // lane index to remove after frame

    // ─── MAIN LOOP ───────────────────────────────
    while (!glfwWindowShouldClose(win)) {
        glfwPollEvents();
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        float dt = io.DeltaTime;
        if (statusTimer > 0.f) statusTimer -= dt;

        ImGuiViewport* vp=ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->Pos);
        ImGui::SetNextWindowSize(vp->Size);
        ImGui::SetNextWindowBgAlpha(1.f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,0.f);
        ImGui::Begin("##root",nullptr,
            ImGuiWindowFlags_NoTitleBar|ImGuiWindowFlags_NoResize|
            ImGuiWindowFlags_NoMove|ImGuiWindowFlags_NoScrollbar|
            ImGuiWindowFlags_NoBringToFrontOnFocus);
        ImGui::PopStyleVar();

        // ── Title row ──────────────────────────
        ImGui::PushStyleColor(ImGuiCol_Text,COL_ACCENT);
        ImGui::Text("  RHYTHMBOT"); ImGui::PopStyleColor();
        ImGui::SameLine(); ImGui::TextDisabled("v2.1");
        ImGui::SameLine();

        // Status message (fades out)
        if (statusTimer > 0.f) {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text,{0.4f,0.9f,0.5f,min(1.f,statusTimer)});
            ImGui::TextUnformatted(statusMsg.c_str());
            ImGui::PopStyleColor();
        }

        // START/STOP button
        bool anyRunning = g_Settings.masterActive.load();
        float btnW = 160.f;
        ImGui::SetCursorPosX(ImGui::GetWindowWidth()-btnW-14.f);
        if (!anyRunning) {
            ImGui::PushStyleColor(ImGuiCol_Button,       {0.14f,0.36f,0.20f,1.f});
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{0.18f,0.50f,0.26f,1.f});
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, {0.24f,0.62f,0.32f,1.f});
            if (ImGui::Button("  ▶  START ALL",{btnW,0})) startAll();
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button,       {0.42f,0.10f,0.10f,1.f});
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{0.58f,0.14f,0.14f,1.f});
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, {0.72f,0.18f,0.18f,1.f});
            if (ImGui::Button("  ⏹  STOP ALL",{btnW,0})) stopAll();
        }
        ImGui::PopStyleColor(3);
        ImGui::Separator();

        if (ImGui::BeginTabBar("##tabs")) {

            // ══════════════════════════════════════
            //  TAB: LANES
            // ══════════════════════════════════════
            if (ImGui::BeginTabItem("  Lanes  ")) {
                ImGui::Spacing();

                // Top bar: ADD button + lane count
                ImGui::PushStyleColor(ImGuiCol_Button,       {0.14f,0.24f,0.42f,1.f});
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{0.20f,0.32f,0.58f,1.f});
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, {0.28f,0.42f,0.72f,1.f});
                if (ImGui::Button("  +  Add Lane")) { addLane(); }
                ImGui::PopStyleColor(3);
                ImGui::SameLine();
                {
                    lock_guard<mutex> lk(g_LanesMtx);
                    ImGui::TextDisabled("%d lane(s) total", (int)g_Lanes.size());
                }
                ImGui::Spacing();

                // Scrollable lane list
                float listH = ImGui::GetContentRegionAvail().y;
                ImGui::BeginChild("##laneList", {0, listH}, false);

                // Snapshot lane pointers (safe read under lock)
                vector<LaneConfig*> snapshot;
                {
                    lock_guard<mutex> lk(g_LanesMtx);
                    for (auto& l : g_Lanes) snapshot.push_back(l.get());
                }

                float laneW = max(160.f,
                    (ImGui::GetContentRegionAvail().x
                     - (float)(snapshot.size()-1)*style.ItemSpacing.x)
                    / max(1,(int)snapshot.size()));
                // Cap at 6 per row before wrapping
                if (snapshot.size() > 6) laneW = (ImGui::GetContentRegionAvail().x - 5.f*style.ItemSpacing.x) / 6.f;

                for (int i = 0; i < (int)snapshot.size(); i++) {
                    LaneConfig* l = snapshot[i];
                    if (i > 0) ImGui::SameLine();

                    bool running = l->running.load();
                    bool holding = l->isHolding.load();
                    bool active  = l->isActive.load();

                    ImVec4 bord = running
                        ? (holding ? ImVec4{0.2f,0.83f,0.6f,0.7f} : ImVec4{0.35f,0.58f,0.95f,0.6f})
                        : ImVec4{0.25f,0.25f,0.45f,0.4f};
                    ImGui::PushStyleColor(ImGuiCol_Border, bord);

                    char cid[16]; snprintf(cid,16,"##lane%d",i);
                    ImGui::BeginChild(cid, {laneW, 0}, true, ImGuiWindowFlags_NoScrollbar);
                    ImGui::PopStyleColor();

                    // Header row: dot + number + REMOVE button
                    StatusDot(active, holding);
                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Text,COL_ACCENT);
                    ImGui::Text("Lane %d", i+1);
                    ImGui::PopStyleColor();
                    ImGui::SameLine();

                    // Status badge
                    if      (holding) { ImGui::PushStyleColor(ImGuiCol_Text,COL_PRESS);   ImGui::Text("[HOLD]");   ImGui::PopStyleColor(); }
                    else if (active)  { ImGui::PushStyleColor(ImGuiCol_Text,COL_RELEASE); ImGui::Text("[WATCH]");  ImGui::PopStyleColor(); }
                    else if (running) { ImGui::PushStyleColor(ImGuiCol_Text,COL_RETAP);   ImGui::Text("[PAUSED]"); ImGui::PopStyleColor(); }
                    else              { ImGui::TextDisabled("[IDLE]"); }

                    // REMOVE button — right-aligned
                    float removeW = ImGui::CalcTextSize("X").x + style.FramePadding.x*2.f + 4.f;
                    ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - removeW);
                    ImGui::PushStyleColor(ImGuiCol_Button,       {0.45f,0.10f,0.10f,1.f});
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{0.65f,0.14f,0.14f,1.f});
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, {0.80f,0.18f,0.18f,1.f});
                    char rlbl[16]; snprintf(rlbl,16,"X##rm%d",i);
                    if (ImGui::SmallButton(rlbl)) removePending = i;
                    ImGui::PopStyleColor(3);

                    ImGui::Separator();
                    ImGui::Checkbox("Enable##en",&l->enabled);
                    ImGui::Spacing();

                    // X
                    ImGui::Text("X"); ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1);
                    ImGui::PushID(i*10+0);
                    ImGui::InputInt("##x",&l->x,1,10);
                    ImGui::PopID();

                    // Y
                    ImGui::Text("Y"); ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1);
                    ImGui::PushID(i*10+1);
                    ImGui::InputInt("##y",&l->y,1,10);
                    ImGui::PopID();

                    // Key
                    ImGui::Text("Key"); ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1);
                    ImGui::PushID(i*10+2);
                    ImGui::InputText("##k",l->keyStr,4);
                    ImGui::PopID();

                    ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();

                    // Pixel meters
                    int pw = l->pressWhitePx.load();
                    int ht = l->holdTailPx.load();
                    ImGui::TextDisabled("Press px");
                    ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                        pw>=g_Settings.pressWhiteReq.load()
                            ? ImVec4{0.2f,0.83f,0.6f,1.f}
                            : ImVec4{0.3f,0.3f,0.55f,1.f});
                    char pb[12]; snprintf(pb,12,"%d",pw);
                    ImGui::ProgressBar((float)pw/80.f,{-1,7},pb);
                    ImGui::PopStyleColor();

                    ImGui::TextDisabled("Hold px");
                    ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                        ht>=g_Settings.holdTailReq.load()
                            ? ImVec4{0.98f,0.75f,0.14f,1.f}
                            : ImVec4{0.3f,0.3f,0.55f,1.f});
                    char hb[12]; snprintf(hb,12,"%d",ht);
                    ImGui::ProgressBar((float)ht/60.f,{-1,7},hb);
                    ImGui::PopStyleColor();
                    ImGui::Spacing();

                    // Per-lane start/stop
                    if (!running) {
                        ImGui::PushStyleColor(ImGuiCol_Button,{0.12f,0.28f,0.16f,1.f});
                        if (ImGui::Button("Start##sl",{-1,0})) startLane(l);
                        ImGui::PopStyleColor();
                    } else {
                        ImGui::PushStyleColor(ImGuiCol_Button,{0.35f,0.10f,0.10f,1.f});
                        if (ImGui::Button("Stop##sl",{-1,0})) stopLane(l);
                        ImGui::PopStyleColor();
                    }

                    ImGui::EndChild();
                }
                ImGui::EndChild(); // laneList
                ImGui::EndTabItem();
            }

            // ══════════════════════════════════════
            //  TAB: SETTINGS
            // ══════════════════════════════════════
            if (ImGui::BeginTabItem("  Settings  ")) {
                ImGui::Spacing();
                float half=(ImGui::GetContentRegionAvail().x-style.ItemSpacing.x)/2.f;
                float ch=ImGui::GetContentRegionAvail().y;

                ImGui::BeginChild("##sL",{half,ch},false);

                ImGui::PushStyleColor(ImGuiCol_Text,COL_ACCENT);
                ImGui::Text("  TIMING"); ImGui::PopStyleColor();
                ImGui::Separator(); ImGui::Spacing();
                if (ImGui::BeginTable("##t1",2,ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn("L",ImGuiTableColumnFlags_WidthStretch,1.4f);
                    ImGui::TableSetupColumn("V",ImGuiTableColumnFlags_WidthStretch,1.f);
                    DragIntRow("Spam Cooldown (ms)", g_Settings.spamCooldownMs,    1,0,500,"Min ms between retaps");
                    DragIntRow("Key Tap Delay (ms)", g_Settings.keyTapDelayMs,     1,0,50, "Pause between key-up and key-down on retap");
                    DragIntRow("Dark Release Frames",g_Settings.darkFramesToRelease,1,1,30,"Consecutive dark frames to release hold");
                    ImGui::EndTable();
                }
                ImGui::Spacing(); ImGui::Spacing();

                ImGui::PushStyleColor(ImGuiCol_Text,COL_ACCENT);
                ImGui::Text("  DETECTION"); ImGui::PopStyleColor();
                ImGui::Separator(); ImGui::Spacing();
                if (ImGui::BeginTable("##t2",2,ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn("L",ImGuiTableColumnFlags_WidthStretch,1.4f);
                    ImGui::TableSetupColumn("V",ImGuiTableColumnFlags_WidthStretch,1.f);
                    DragIntRow("White Threshold",    g_Settings.whiteThreshold,  1,100,255,"Min brightness for note head");
                    DragIntRow("Tail Min",           g_Settings.tailMin,          1,0,200, "Gray tail min brightness");
                    DragIntRow("Tail Max",           g_Settings.tailMax,          1,100,255,"Gray tail max brightness");
                    DragIntRow("Press White Req",    g_Settings.pressWhiteReq,    1,1,100, "Min white pixels to trigger press");
                    DragIntRow("Hold Tail Req",      g_Settings.holdTailReq,      1,1,100, "Min gray pixels to keep holding");
                    ImGui::EndTable();
                }
                ImGui::EndChild();
                ImGui::SameLine();

                ImGui::BeginChild("##sR",{half,ch},false);

                ImGui::PushStyleColor(ImGuiCol_Text,COL_ACCENT);
                ImGui::Text("  SCAN ZONES"); ImGui::PopStyleColor();
                ImGui::Separator(); ImGui::Spacing();
                if (ImGui::BeginTable("##t3",2,ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn("L",ImGuiTableColumnFlags_WidthStretch,1.4f);
                    ImGui::TableSetupColumn("V",ImGuiTableColumnFlags_WidthStretch,1.f);
                    DragIntRow("Hold Zone Above (px)",g_Settings.holdAbove,       5,50,600,"Scan start above hit circle");
                    DragIntRow("Hold Zone Below (px)",g_Settings.holdBelow,       5,0,200, "Scan end above hit circle");
                    DragIntRow("Press Scan Width",    g_Settings.pressScanWidth,  1,4,60,  "Width of press zone strip");
                    DragIntRow("Hold Scan Width",     g_Settings.holdScanWidth,   1,4,60,  "Width of hold zone strip");
                    ImGui::EndTable();
                }
                ImGui::Spacing(); ImGui::Spacing();

                // Zone diagram
                ImGui::PushStyleColor(ImGuiCol_Text,COL_ACCENT);
                ImGui::Text("  ZONE DIAGRAM"); ImGui::PopStyleColor();
                ImGui::Separator(); ImGui::Spacing();
                {
                    int above2=g_Settings.holdAbove.load(), below2=g_Settings.holdBelow.load();
                    ImVec2 dp=ImGui::GetCursorScreenPos();
                    float dw=ImGui::GetContentRegionAvail().x-8.f;
                    float cx=dp.x+dw*0.5f, totalH=180.f;
                    float sf=totalH/(float)(above2+60);
                    auto* dl2=ImGui::GetWindowDrawList();
                    dl2->AddLine({cx,dp.y},{cx,dp.y+totalH},IM_COL32(60,60,100,180),1.f);
                    float ht_f=dp.y, hb_f=dp.y+(above2-below2)*sf;
                    dl2->AddRectFilled({cx-22,ht_f},{cx+22,hb_f},IM_COL32(120,90,20,80));
                    dl2->AddRect({cx-22,ht_f},{cx+22,hb_f},IM_COL32(251,191,36,160),3.f);
                    dl2->AddText({cx-20,ht_f+2},IM_COL32(251,191,36,220),"HOLD ZONE");
                    float pt_f=dp.y+above2*sf, pb_f=pt_f+30.f*sf;
                    dl2->AddRectFilled({cx-22,pt_f},{cx+22,pb_f},IM_COL32(20,60,120,80));
                    dl2->AddRect({cx-22,pt_f},{cx+22,pb_f},IM_COL32(56,189,248,160),3.f);
                    dl2->AddText({cx-20,pt_f+2},IM_COL32(56,189,248,220),"PRESS");
                    float cy=pb_f+12.f;
                    dl2->AddCircle({cx,cy},16.f,IM_COL32(150,150,200,120),32,2.f);
                    dl2->AddText({cx+22,cy-7},IM_COL32(150,150,200,180),"hit circle");
                    ImGui::Dummy({dw,totalH+30.f});
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            // ══════════════════════════════════════
            //  TAB: CONFIG (save/load/presets)
            // ══════════════════════════════════════
            if (ImGui::BeginTabItem("  Config  ")) {
                ImGui::Spacing();

                ImGui::PushStyleColor(ImGuiCol_Text,COL_ACCENT);
                ImGui::Text("  QUICK SAVE / LOAD"); ImGui::PopStyleColor();
                ImGui::Separator(); ImGui::Spacing();

                // Auto save/load
                ImGui::PushStyleColor(ImGuiCol_Button,       {0.14f,0.28f,0.45f,1.f});
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{0.20f,0.38f,0.60f,1.f});
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, {0.26f,0.48f,0.75f,1.f});
                if (ImGui::Button("Save  rhythmbot.cfg", {-1,0})) {
                    saveConfig();
                    statusMsg="Saved rhythmbot.cfg"; statusTimer=3.f;
                }
                ImGui::PopStyleColor(3);
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Button,       {0.14f,0.36f,0.20f,1.f});
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{0.18f,0.50f,0.26f,1.f});
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, {0.24f,0.62f,0.32f,1.f});
                if (ImGui::Button("Load  rhythmbot.cfg", {-1,0})) {
                    loadConfig();
                    statusMsg="Loaded rhythmbot.cfg"; statusTimer=3.f;
                }
                ImGui::PopStyleColor(3);
                ImGui::Spacing(); ImGui::Spacing();

                // Named presets
                ImGui::PushStyleColor(ImGuiCol_Text,COL_ACCENT);
                ImGui::Text("  NAMED PRESETS"); ImGui::PopStyleColor();
                ImGui::Separator(); ImGui::Spacing();

                // Save preset
                ImGui::Text("Name:"); ImGui::SameLine();
                ImGui::SetNextItemWidth(180.f);
                ImGui::InputText("##sname",saveNameBuf,64);
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button,       {0.14f,0.28f,0.45f,1.f});
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{0.20f,0.38f,0.60f,1.f});
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, {0.26f,0.48f,0.75f,1.f});
                if (ImGui::Button("Save Preset")) {
                    savePreset(saveNameBuf);
                    statusMsg=string("Saved preset: ")+saveNameBuf; statusTimer=3.f;
                }
                ImGui::PopStyleColor(3);

                ImGui::Spacing();

                // List & load presets
                auto presets = listPresets();
                if (presets.empty()) {
                    ImGui::TextDisabled("No presets found.");
                } else {
                    ImGui::Text("Saved presets:");
                    ImGui::Spacing();
                    for (auto& p : presets) {
                        ImGui::PushID(p.c_str());
                        ImGui::PushStyleColor(ImGuiCol_Button,       {0.14f,0.36f,0.20f,1.f});
                        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{0.18f,0.50f,0.26f,1.f});
                        ImGui::PushStyleColor(ImGuiCol_ButtonActive, {0.24f,0.62f,0.32f,1.f});
                        string loadLbl = "Load  " + p;
                        if (ImGui::Button(loadLbl.c_str(), {ImGui::GetContentRegionAvail().x*0.7f,0})) {
                            loadPreset(p);
                            statusMsg="Loaded preset: "+p; statusTimer=3.f;
                        }
                        ImGui::PopStyleColor(3);
                        ImGui::SameLine();
                        // Delete preset
                        ImGui::PushStyleColor(ImGuiCol_Button,       {0.35f,0.10f,0.10f,1.f});
                        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{0.52f,0.14f,0.14f,1.f});
                        ImGui::PushStyleColor(ImGuiCol_ButtonActive, {0.68f,0.18f,0.18f,1.f});
                        if (ImGui::SmallButton("Del")) {
                            fs::remove("preset_"+p+".cfg");
                            statusMsg="Deleted preset: "+p; statusTimer=3.f;
                        }
                        ImGui::PopStyleColor(3);
                        ImGui::PopID();
                    }
                }

                ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
                ImGui::TextDisabled("Config files are saved next to the executable.");
                ImGui::TextDisabled("Format: plain text INI, human-readable.");
                ImGui::EndTabItem();
            }

            // ══════════════════════════════════════
            //  TAB: DEBUG
            // ══════════════════════════════════════
            if (ImGui::BeginTabItem("  Debug  ")) {
                ImGui::Spacing();
                ImGui::SameLine(ImGui::GetWindowWidth()-80.f);
                if (ImGui::SmallButton("Clear All")) {
                    lock_guard<mutex> lk(g_LanesMtx);
                    for (auto& l:g_Lanes) l->log.clear();
                }

                vector<LaneConfig*> snap;
                { lock_guard<mutex> lk(g_LanesMtx); for (auto& l:g_Lanes) snap.push_back(l.get()); }

                if (snap.empty()) { ImGui::TextDisabled("No lanes. Add lanes in the Lanes tab."); }
                else {
                    float lw=(ImGui::GetContentRegionAvail().x-(float)(snap.size()-1)*style.ItemSpacing.x)/(float)snap.size();
                    if (lw < 100.f) lw = 100.f;
                    float lh=ImGui::GetContentRegionAvail().y;

                    for (int i=0;i<(int)snap.size();i++) {
                        LaneConfig* l=snap[i];
                        if (i>0) ImGui::SameLine();

                        ImGui::PushStyleColor(ImGuiCol_ChildBg,{0.04f,0.04f,0.08f,1.f});
                        char cid[16]; snprintf(cid,16,"##dbg%d",i);
                        ImGui::BeginChild(cid,{lw,lh},true);
                        ImGui::PopStyleColor();

                        StatusDot(l->isActive.load(),l->isHolding.load()); ImGui::SameLine();
                        ImGui::PushStyleColor(ImGuiCol_Text,COL_ACCENT);
                        ImGui::Text("[%s] L%d",l->keyStr,i+1); ImGui::PopStyleColor();
                        ImGui::SameLine();
                        float clrX=ImGui::GetCursorPosX()+ImGui::GetContentRegionAvail().x-42.f;
                        ImGui::SetCursorPosX(clrX);
                        char clb[12]; snprintf(clb,12,"Clr##d%d",i);
                        if (ImGui::SmallButton(clb)) l->log.clear();
                        ImGui::Separator();

                        {
                            lock_guard<mutex> lk(l->log.mtx);
                            for (auto& e:l->log.lines) {
                                ImVec4 tc;
                                switch(e.type){case 1:tc=COL_PRESS;break;case 2:tc=COL_RELEASE;break;
                                               case 3:tc=COL_RETAP;break;case 4:tc=COL_ERROR;break;
                                               default:tc=COL_INFO;}
                                ImGui::PushStyleColor(ImGuiCol_Text,tc);
                                ImGui::TextUnformatted(e.text.c_str());
                                ImGui::PopStyleColor();
                            }
                        }
                        if (l->log.autoScroll && ImGui::GetScrollY()>=ImGui::GetScrollMaxY()-20.f)
                            ImGui::SetScrollHereY(1.f);
                        ImGui::EndChild();
                    }
                }
                ImGui::EndTabItem();
            }

            // ══════════════════════════════════════
            //  TAB: ABOUT
            // ══════════════════════════════════════
            if (ImGui::BeginTabItem("  About  ")) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text,COL_ACCENT);
                ImGui::SetCursorPosX((ImGui::GetWindowWidth()-180.f)*0.5f);
                ImGui::Text("RHYTHMBOT v2.1"); ImGui::PopStyleColor();
                ImGui::SetCursorPosX((ImGui::GetWindowWidth()-250.f)*0.5f);
                ImGui::TextDisabled("Pixel-perfect rhythm game automation");
                ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
                ImGui::TextColored(COL_ACCENT,"Compile"); ImGui::Spacing();
                ImGui::TextWrapped("g++ appui.cpp backends/imgui_impl_glfw.cpp backends/imgui_impl_opengl3.cpp imgui.cpp imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp -o botui -std=c++17 -I. -lX11 -lXtst -lXcomposite -lGL $(pkg-config --cflags --libs glfw3) -pthread -O2");
                ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
                ImGui::TextColored(COL_ACCENT,"Fedora/Wayland"); ImGui::Spacing();
                ImGui::TextWrapped("Log out and select GNOME on Xorg at the login screen. XGetImage does not work under Wayland.");
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }

        ImGui::End();

        // ── Handle pending lane removal (safe, after UI frame) ──
        if (removePending >= 0) {
            removeLane(removePending);
            removePending = -1;
        }

        // Render
        ImGui::Render();
        int fw,fh; glfwGetFramebufferSize(win,&fw,&fh);
        glViewport(0,0,fw,fh);
        glClearColor(0.06f,0.06f,0.10f,1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(win);
    }

    // Auto-save on exit
    saveConfig();
    stopAll();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(win);
    glfwTerminate();
    return 0;
}
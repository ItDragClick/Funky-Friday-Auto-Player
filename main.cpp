#include <iostream>
#include <string>
#include <thread>
#include <chrono>
#include <csignal>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#include <X11/Xatom.h>

using namespace std;

// --- CONFIGURATION ---
const int WHITE_THRESHOLD        = 200;  // note head: all rgb above this
const int TAIL_MIN               = 100;  // gray tail: all rgb above this
const int TAIL_MAX               = 210;  // gray tail: all rgb below this

const int PRESS_WHITE_REQUIRED   = 10;   // min white pixels to trigger press
const int HOLD_TAIL_REQUIRED     = 8;    // min gray pixels to count as tail

const int PRESS_SCAN_WIDTH       = 20;   // width of press zone strip
const int HOLD_SCAN_WIDTH        = 30;   // width of hold zone strip (wider = more reliable)

// Hold zone: scans from (y - HOLD_ABOVE) to (y - HOLD_BELOW)
// Sits above the hit circle, detects the incoming gray tail
const int HOLD_ABOVE             = 200;  // top of hold scan (px above hit circle)
const int HOLD_BELOW             = 80;   // bottom of hold scan (px above hit circle)

const int SPAM_COOLDOWN_MS       = 50;
const int KEY_TAP_DELAY_MS       = 8;
const int DARK_FRAMES_TO_RELEASE = 8;   // hold zone must be dark for this many frames to release

Display* display_ptr     = nullptr;
KeyCode  current_keycode = 0;
Window   press_overlay   = 0;  // red/blue bar = press zone
Window   hold_overlay    = 0;  // yellow bar   = hold zone

void set_win_color(Window win, const string& c) {
    if (!display_ptr || !win) return;
    XColor col, exact;
    Colormap cmap = DefaultColormap(display_ptr, DefaultScreen(display_ptr));
    if (XAllocNamedColor(display_ptr, cmap, c.c_str(), &col, &exact)) {
        XSetWindowBackground(display_ptr, win, col.pixel);
        XClearWindow(display_ptr, win);
        XFlush(display_ptr);
    }
}

void handle_exit(int) {
    if (display_ptr && current_keycode) {
        XTestFakeKeyEvent(display_ptr, current_keycode, False, CurrentTime);
        if (press_overlay) XDestroyWindow(display_ptr, press_overlay);
        if (hold_overlay)  XDestroyWindow(display_ptr, hold_overlay);
        XFlush(display_ptr);
        XCloseDisplay(display_ptr);
    }
    cout << "\nBot stopped.\n";
    exit(0);
}

Window make_overlay(Display* dpy, int x, int y, int w, int h) {
    Window root = DefaultRootWindow(dpy);
    XSetWindowAttributes attrs;
    attrs.override_redirect = True;
    Window win = XCreateWindow(dpy, root, x, y, w, h, 0,
                               CopyFromParent, InputOutput, CopyFromParent,
                               CWOverrideRedirect, &attrs);
    Atom wm_state    = XInternAtom(dpy, "_NET_WM_STATE", False);
    Atom state_above = XInternAtom(dpy, "_NET_WM_STATE_ABOVE", False);
    XChangeProperty(dpy, win, wm_state, XA_ATOM, 32,
                    PropModeReplace, (unsigned char*)&state_above, 1);
    XMapWindow(dpy, win);
    return win;
}

int count_pixels(XImage* img, int w, int h,
                 int& white_out, int& tail_out) {
    white_out = 0; tail_out = 0;
    for (int row = 0; row < h; row++) {
        for (int col = 0; col < w; col++) {
            unsigned long px = XGetPixel(img, col, row);
            int r = (px >> 16) & 0xFF;
            int g = (px >>  8) & 0xFF;
            int b =  px        & 0xFF;
            if (r > WHITE_THRESHOLD && g > WHITE_THRESHOLD && b > WHITE_THRESHOLD)
                white_out++;
            else if (r > TAIL_MIN && g > TAIL_MIN && b > TAIL_MIN &&
                     r < TAIL_MAX && g < TAIL_MAX && b < TAIL_MAX)
                tail_out++;
        }
    }
    return white_out + tail_out;
}

int main(int argc, char* argv[]) {
    if (argc < 4) {
        cout << "Usage: ./bot <x> <y> <key>\n\n";
        cout << "  x   = center X of the note lane\n";
        cout << "  y   = Y of your perfect press point (e.g. 988)\n";
        cout << "  key = key to press\n\n";
        cout << "Two scan zones:\n";
        cout << "  PRESS zone: y-30 to y       — triggers keypress (sick timing)\n";
        cout << "  HOLD  zone: y-200 to y-80   — detects gray tail, keeps key held\n\n";
        cout << "Example:\n";
        cout << "  ./bot 698  988 d\n";
        cout << "  ./bot 882  988 f\n";
        cout << "  ./bot 1064 988 j\n";
        cout << "  ./bot 1250 988 k\n";
        return 1;
    }

    int    x       = stoi(argv[1]);
    int    y       = stoi(argv[2]);
    string key_str = argv[3];

    // Press zone: tight strip at hit point
    int press_top = y - 30;
    int press_h   = 30;
    int press_x   = x - (PRESS_SCAN_WIDTH / 2);

    // Hold zone: above hit circle, detects tail
    int hold_top = y - HOLD_ABOVE;
    int hold_h   = HOLD_ABOVE - HOLD_BELOW;
    int hold_x   = x - (HOLD_SCAN_WIDTH / 2);
    if (hold_top < 0) hold_top = 0;

    Display* display = XOpenDisplay(NULL);
    if (!display) { cout << "Error: Cannot open display.\n"; return 1; }
    display_ptr = display;

    // Indicator bars
    press_overlay = make_overlay(display, press_x - 6, press_top, 4, press_h);
    hold_overlay  = make_overlay(display, hold_x  - 6, hold_top,  4, hold_h);
    set_win_color(press_overlay, "gray");
    set_win_color(hold_overlay,  "gray");

    KeySym  keysym     = XStringToKeysym(key_str.c_str());
    current_keycode    = XKeysymToKeycode(display, keysym);
    KeyCode toggle_key = XKeysymToKeycode(display, XStringToKeysym("F8"));
    Window  root       = DefaultRootWindow(display);
    signal(SIGINT, handle_exit);

    bool   is_holding   = false;
    bool   is_active    = false;
    bool   f8_prev      = false;
    string prev_logged  = "";
    int    dark_frames  = 0;   // hold zone dark frame counter
    auto   last_press   = chrono::steady_clock::now();

    cout << "[" << key_str << "] Bot ready (dual-zone mode).\n";
    cout << "  PRESS zone: x=" << press_x << " y=" << press_top << " h=" << press_h << "\n";
    cout << "  HOLD  zone: x=" << hold_x  << " y=" << hold_top  << " h=" << hold_h  << "\n";
    cout << "  Gray bar = press zone. Yellow bar = hold zone.\n";
    cout << "PAUSED — F8 to toggle.\n";

    while (true) {
        // F8 toggle
        char kb[32]; XQueryKeymap(display, kb);
        bool f8 = (kb[toggle_key/8] & (1 << (toggle_key%8))) != 0;
        if (f8 && !f8_prev) {
            is_active = !is_active;
            if (is_active) {
                cout << "[" << key_str << "] RESUMED\n";
                set_win_color(press_overlay, "blue");
                set_win_color(hold_overlay,  "yellow");
            } else {
                cout << "[" << key_str << "] PAUSED\n";
                set_win_color(press_overlay, "gray");
                set_win_color(hold_overlay,  "gray");
                if (is_holding) {
                    XTestFakeKeyEvent(display, current_keycode, False, CurrentTime);
                    XFlush(display); is_holding = false;
                }
                dark_frames = 0;
            }
        }
        f8_prev = f8;

        if (!is_active) { this_thread::sleep_for(chrono::milliseconds(50)); continue; }

        // --- PRESS ZONE scan ---
        XImage* press_img = XGetImage(display, root, press_x, press_top,
                                      PRESS_SCAN_WIDTH, press_h, AllPlanes, ZPixmap);
        int press_white = 0, press_tail = 0;
        if (press_img) {
            count_pixels(press_img, PRESS_SCAN_WIDTH, press_h, press_white, press_tail);
            XDestroyImage(press_img);
        }
        bool press_has_note = (press_white >= PRESS_WHITE_REQUIRED);

        // --- HOLD ZONE scan ---
        XImage* hold_img = XGetImage(display, root, hold_x, hold_top,
                                     HOLD_SCAN_WIDTH, hold_h, AllPlanes, ZPixmap);
        int hold_white = 0, hold_tail = 0;
        if (hold_img) {
            count_pixels(hold_img, HOLD_SCAN_WIDTH, hold_h, hold_white, hold_tail);
            XDestroyImage(hold_img);
        }
        // Hold zone sees tail OR another white note above = keep holding
        bool hold_has_content = (hold_white >= PRESS_WHITE_REQUIRED) ||
                                (hold_tail  >= HOLD_TAIL_REQUIRED);

        // Dark frame debounce on hold zone
        if (!hold_has_content) dark_frames++;
        else                   dark_frames = 0;
        bool hold_truly_dark = (dark_frames >= DARK_FRAMES_TO_RELEASE);

        auto now = chrono::steady_clock::now();

        // Log state changes
        string state_str = string(press_has_note ? "PRESS_HIT " : "PRESS_DARK ") +
                           (hold_has_content ? "HOLD_CONTENT" : "HOLD_DARK");
        if (state_str != prev_logged) {
            cout << "[" << key_str << "] " << state_str
                 << "  pw=" << press_white << " ht=" << hold_tail << "/" << hold_white
                 << "  holding=" << is_holding << "\n";
            prev_logged = state_str;
        }

        // --- KEY LOGIC ---
        if (!is_holding) {
            // Press when note arrives at press zone
            if (press_has_note) {
                is_holding = true;
                dark_frames = 0;
                set_win_color(press_overlay, "red");
                XTestFakeKeyEvent(display, current_keycode, True, CurrentTime);
                XFlush(display);
                last_press = now;
                cout << "[" << key_str << "] >>> PRESS+HOLD\n";
            }
        } else {
            // Release only when BOTH zones are dark (no note in press zone, no tail in hold zone)
            if (press_has_note == false && hold_truly_dark) {
                is_holding = false;
                dark_frames = 0;
                set_win_color(press_overlay, "blue");
                XTestFakeKeyEvent(display, current_keycode, False, CurrentTime);
                XFlush(display);
                cout << "[" << key_str << "] >>> RELEASE\n";
            }
            // Retap: new note arrived at press zone while we were holding (consecutive notes)
            else if (press_has_note) {
                auto ms = chrono::duration_cast<chrono::milliseconds>(now - last_press).count();
                if (ms > SPAM_COOLDOWN_MS) {
                    set_win_color(press_overlay, "green");
                    cout << "[" << key_str << "] >>> RETAP (" << ms << "ms)\n";
                    XTestFakeKeyEvent(display, current_keycode, False, CurrentTime);
                    XFlush(display);
                    this_thread::sleep_for(chrono::milliseconds(KEY_TAP_DELAY_MS));
                    XTestFakeKeyEvent(display, current_keycode, True, CurrentTime);
                    XFlush(display);
                    last_press = chrono::steady_clock::now();
                    set_win_color(press_overlay, "red");
                }
            }
        }

        this_thread::sleep_for(chrono::milliseconds(1));
    }
    return 0;
}
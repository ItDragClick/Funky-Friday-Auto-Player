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
#include <X11/extensions/Xcomposite.h>

using namespace std;

const int WHITE_THRESHOLD        = 200;
const int TAIL_MIN               = 100;
const int TAIL_MAX               = 210;
const int PRESS_WHITE_REQUIRED   = 10;
const int HOLD_TAIL_REQUIRED     = 8;
const int PRESS_SCAN_WIDTH       = 20;
const int HOLD_SCAN_WIDTH        = 30;
const int HOLD_ABOVE             = 200;
const int HOLD_BELOW             = 80;
const int SPAM_COOLDOWN_MS       = 50;
const int KEY_TAP_DELAY_MS       = 8;
const int DARK_FRAMES_TO_RELEASE = 8;

Display* display_ptr     = nullptr;
KeyCode  current_keycode = 0;
Window   press_overlay   = 0;
Window   hold_overlay    = 0;
int      screen_w        = 0;
int      screen_h        = 0;
Window   capture_target  = 0; // what we XGetImage from

int x_error_handler(Display*, XErrorEvent*) { return 0; } // silently ignore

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

void force_key_up(Display* dpy, KeyCode kc) {
    XTestFakeKeyEvent(dpy, kc, False, CurrentTime);
    XFlush(dpy);
    this_thread::sleep_for(chrono::milliseconds(5));
    XTestFakeKeyEvent(dpy, kc, False, CurrentTime);
    XFlush(dpy);
}

void handle_exit(int) {
    if (display_ptr && current_keycode) {
        force_key_up(display_ptr, current_keycode);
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
    XFlush(dpy);
    return win;
}

XImage* safe_get_image(Display* dpy, int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > screen_w) w = screen_w - x;
    if (y + h > screen_h) h = screen_h - y;
    if (w <= 0 || h <= 0) return nullptr;
    return XGetImage(dpy, capture_target, x, y, w, h, AllPlanes, ZPixmap);
}

void count_pixels(XImage* img, int& white_out, int& tail_out) {
    white_out = 0; tail_out = 0;
    if (!img) return;
    for (int row = 0; row < img->height; row++) {
        for (int col = 0; col < img->width; col++) {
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
}

int main(int argc, char* argv[]) {
    if (argc < 4) {
        cout << "Usage: ./bot <x> <y> <key>\n\n";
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

    Display* display = XOpenDisplay(NULL);
    if (!display) { cout << "Error: Cannot open display.\n"; return 1; }
    display_ptr = display;
    XSetErrorHandler(x_error_handler);

    int scr  = DefaultScreen(display);
    screen_w = DisplayWidth(display,  scr);
    screen_h = DisplayHeight(display, scr);
    Window root = DefaultRootWindow(display);
    cout << "Screen: " << screen_w << "x" << screen_h << "\n";

    // --- Try to use Xcomposite overlay window for capture ---
    // This works on composited desktops (GNOME/Mutter on Fedora)
    // where XGetImage on root fails with BadMatch.
    int comp_event, comp_error;
    bool has_composite = XCompositeQueryExtension(display, &comp_event, &comp_error);
    if (has_composite) {
        int comp_major = 0, comp_minor = 0;
        XCompositeQueryVersion(display, &comp_major, &comp_minor);
        cout << "Xcomposite " << comp_major << "." << comp_minor << " found.\n";

        if (comp_major > 0 || comp_minor >= 3) {
            // Get the composite overlay window — this IS the composited screen
            capture_target = XCompositeGetOverlayWindow(display, root);
            if (capture_target) {
                cout << "Using Xcomposite overlay for screen capture.\n";
                // Allow input passthrough on overlay so it doesn't block clicks
                XserverRegion region = XFixesCreateRegion(display, nullptr, 0);
                // We won't call XFixes here to keep deps simple — just map and use
            } else {
                cout << "Composite overlay unavailable, falling back to root.\n";
                capture_target = root;
            }
        } else {
            cout << "Xcomposite too old, falling back to root.\n";
            capture_target = root;
        }
    } else {
        cout << "No Xcomposite, using root window for capture.\n";
        capture_target = root;
    }

    // Test capture immediately to catch issues before game starts
    XImage* test = safe_get_image(display, x, y, 2, 2);
    if (test) {
        cout << "Screen capture test: OK\n";
        XDestroyImage(test);
    } else {
        cout << "WARNING: Screen capture test failed.\n";
        cout << "If bot doesn't work, try: export DISPLAY=:0 before running.\n";
        // Fall back to root anyway and keep going
        capture_target = root;
    }

    int press_top = y - 30;   if (press_top < 0) press_top = 0;
    int press_h   = 30;
    int press_x   = x - (PRESS_SCAN_WIDTH / 2); if (press_x < 0) press_x = 0;

    int hold_top  = y - HOLD_ABOVE; if (hold_top < 0) hold_top = 0;
    int hold_h    = HOLD_ABOVE - HOLD_BELOW;
    int hold_x    = x - (HOLD_SCAN_WIDTH / 2);  if (hold_x < 0) hold_x = 0;

    press_overlay = make_overlay(display, press_x - 6, press_top, 4, press_h);
    hold_overlay  = make_overlay(display, hold_x  - 6, hold_top,  4, hold_h);
    set_win_color(press_overlay, "gray");
    set_win_color(hold_overlay,  "gray");

    KeySym  keysym     = XStringToKeysym(key_str.c_str());
    current_keycode    = XKeysymToKeycode(display, keysym);
    KeyCode toggle_key = XKeysymToKeycode(display, XStringToKeysym("F8"));
    signal(SIGINT, handle_exit);

    bool   is_holding  = false;
    bool   is_active   = false;
    bool   f8_prev     = false;
    string prev_logged = "";
    int    dark_frames = 0;
    auto   last_press  = chrono::steady_clock::now();

    cout << "[" << key_str << "] Bot ready.\n";
    cout << "  PRESS zone: x=" << press_x << " y=" << press_top << " h=" << press_h << "\n";
    cout << "  HOLD  zone: x=" << hold_x  << " y=" << hold_top  << " h=" << hold_h  << "\n";
    cout << "PAUSED — F8 to toggle.\n";

    while (true) {
        char kb[32]; XQueryKeymap(display, kb);
        bool f8 = (kb[toggle_key/8] & (1 << (toggle_key%8))) != 0;

        if (f8 && !f8_prev) {
            is_active = !is_active;
            if (is_active) {
                force_key_up(display, current_keycode);
                is_holding = false; dark_frames = 0;
                cout << "[" << key_str << "] RESUMED — sending test tap...\n";
                this_thread::sleep_for(chrono::milliseconds(100));
                XTestFakeKeyEvent(display, current_keycode, True,  CurrentTime);
                XFlush(display);
                this_thread::sleep_for(chrono::milliseconds(30));
                XTestFakeKeyEvent(display, current_keycode, False, CurrentTime);
                XFlush(display);
                cout << "[" << key_str << "] Bot active.\n";
                set_win_color(press_overlay, "blue");
                set_win_color(hold_overlay,  "yellow");
            } else {
                force_key_up(display, current_keycode);
                is_holding = false; dark_frames = 0;
                set_win_color(press_overlay, "gray");
                set_win_color(hold_overlay,  "gray");
                cout << "[" << key_str << "] PAUSED.\n";
            }
        }
        f8_prev = f8;

        if (!is_active) { this_thread::sleep_for(chrono::milliseconds(50)); continue; }

        // --- PRESS ZONE ---
        XImage* press_img = safe_get_image(display, press_x, press_top,
                                           PRESS_SCAN_WIDTH, press_h);
        int press_white = 0, press_tail = 0;
        if (press_img) { count_pixels(press_img, press_white, press_tail); XDestroyImage(press_img); }
        bool press_has_note = (press_white >= PRESS_WHITE_REQUIRED);

        // --- HOLD ZONE ---
        XImage* hold_img = safe_get_image(display, hold_x, hold_top,
                                          HOLD_SCAN_WIDTH, hold_h);
        int hold_white = 0, hold_tail = 0;
        if (hold_img) { count_pixels(hold_img, hold_white, hold_tail); XDestroyImage(hold_img); }
        bool hold_has_content = (hold_white >= PRESS_WHITE_REQUIRED) ||
                                (hold_tail  >= HOLD_TAIL_REQUIRED);

        if (!hold_has_content) dark_frames++;
        else                   dark_frames = 0;
        bool hold_truly_dark = (dark_frames >= DARK_FRAMES_TO_RELEASE);

        auto now = chrono::steady_clock::now();

        string state_str = string(press_has_note ? "PRESS_HIT " : "PRESS_DARK ") +
                           (hold_has_content ? "HOLD_CONTENT" : "HOLD_DARK");
        if (state_str != prev_logged) {
            cout << "[" << key_str << "] " << state_str
                 << "  pw=" << press_white << " ht=" << hold_tail << "/" << hold_white
                 << "  holding=" << is_holding << "\n";
            prev_logged = state_str;
        }

        if (!is_holding) {
            if (press_has_note) {
                is_holding = true; dark_frames = 0;
                set_win_color(press_overlay, "red");
                XTestFakeKeyEvent(display, current_keycode, True, CurrentTime);
                XFlush(display);
                last_press = now;
                cout << "[" << key_str << "] >>> PRESS+HOLD\n";
            }
        } else {
            if (!press_has_note && hold_truly_dark) {
                is_holding = false; dark_frames = 0;
                set_win_color(press_overlay, "blue");
                force_key_up(display, current_keycode);
                cout << "[" << key_str << "] >>> RELEASE\n";
            } else if (press_has_note) {
                auto ms = chrono::duration_cast<chrono::milliseconds>(now - last_press).count();
                if (ms > SPAM_COOLDOWN_MS) {
                    set_win_color(press_overlay, "green");
                    cout << "[" << key_str << "] >>> RETAP (" << ms << "ms)\n";
                    force_key_up(display, current_keycode);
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
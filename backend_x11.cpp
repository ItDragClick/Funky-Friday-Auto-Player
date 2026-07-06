// ─────────────────────────────────────────────────────────────────────────────
//  backend_x11.cpp — X11 display backend implementation
//
//  This is the existing X11 functionality extracted into the DisplayBackend
//  interface. Uses XGetImage for capture, XTest for key simulation,
//  and XQueryKeymap for key state queries.
// ─────────────────────────────────────────────────────────────────────────────

#include "display_backend.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#include <X11/Xatom.h>
#include <X11/extensions/Xcomposite.h>

#include <thread>
#include <chrono>
#include <cstring>
#include <iostream>
#include <algorithm>

static int x11_err_handler(Display*, XErrorEvent*) { return 0; }

class X11Backend : public DisplayBackend {
public:
    ~X11Backend() override { shutdown(); }

    bool init() override {
        dpy_ = XOpenDisplay(NULL);
        if (!dpy_) return false;
        XSetErrorHandler(x11_err_handler);

        int scr = DefaultScreen(dpy_);
        screenW_ = DisplayWidth(dpy_, scr);
        screenH_ = DisplayHeight(dpy_, scr);
        root_ = DefaultRootWindow(dpy_);

        // Determine capture target (root window or composite overlay)
        XImage* test = XGetImage(dpy_, root_, 0, 0, 2, 2, AllPlanes, ZPixmap);
        if (test) {
            XDestroyImage(test);
            captureTarget_ = root_;
        } else {
            int ce1, ce2;
            if (XCompositeQueryExtension(dpy_, &ce1, &ce2)) {
                Window ov = XCompositeGetOverlayWindow(dpy_, root_);
                captureTarget_ = ov ? ov : root_;
            } else {
                captureTarget_ = root_;
            }
        }
        return true;
    }

    int screenWidth()  const override { return screenW_; }
    int screenHeight() const override { return screenH_; }

    CapturedImage captureRegion(int x, int y, int w, int h) override {
        CapturedImage result;
        // Clamp to screen bounds
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        if (x + w > screenW_) w = screenW_ - x;
        if (y + h > screenH_) h = screenH_ - y;
        if (w <= 0 || h <= 0) return result;

        XImage* img = XGetImage(dpy_, captureTarget_, x, y, w, h, AllPlanes, ZPixmap);
        if (!img) return result;

        result.width  = w;
        result.height = h;
        result.pixels.resize(w * h * 4);
        result.valid = true;

        for (int row = 0; row < h; row++) {
            for (int col = 0; col < w; col++) {
                unsigned long px = XGetPixel(img, col, row);
                int idx = (row * w + col) * 4;
                result.pixels[idx + 0] = (px >> 16) & 0xFF;  // R
                result.pixels[idx + 1] = (px >>  8) & 0xFF;  // G
                result.pixels[idx + 2] =  px        & 0xFF;  // B
                result.pixels[idx + 3] = 255;                 // A
            }
        }
        XDestroyImage(img);
        return result;
    }

    void fakeKey(const std::string& keyName, bool press) override {
        KeySym ks = XStringToKeysym(keyName.c_str());
        KeyCode kc = XKeysymToKeycode(dpy_, ks);
        XTestFakeKeyEvent(dpy_, kc, press ? True : False, CurrentTime);
        XFlush(dpy_);
    }

    void forceKeyUp(const std::string& keyName) override {
        KeySym ks = XStringToKeysym(keyName.c_str());
        KeyCode kc = XKeysymToKeycode(dpy_, ks);
        XTestFakeKeyEvent(dpy_, kc, False, CurrentTime); XFlush(dpy_);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        XTestFakeKeyEvent(dpy_, kc, False, CurrentTime); XFlush(dpy_);
    }

    bool isKeyDown(const std::string& keyName) override {
        KeySym ks = XStringToKeysym(keyName.c_str());
        KeyCode kc = XKeysymToKeycode(dpy_, ks);
        char kb[32];
        XQueryKeymap(dpy_, kb);
        return (kb[kc / 8] & (1 << (kc % 8))) != 0;
    }

    uint32_t resolveKey(const std::string& keyName) override {
        KeySym ks = XStringToKeysym(keyName.c_str());
        return (uint32_t)XKeysymToKeycode(dpy_, ks);
    }

    void fakeKeyCode(uint32_t code, bool press) override {
        XTestFakeKeyEvent(dpy_, (KeyCode)code, press ? True : False, CurrentTime);
        XFlush(dpy_);
    }

    void forceKeyUpCode(uint32_t code) override {
        XTestFakeKeyEvent(dpy_, (KeyCode)code, False, CurrentTime); XFlush(dpy_);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        XTestFakeKeyEvent(dpy_, (KeyCode)code, False, CurrentTime); XFlush(dpy_);
    }

    bool isKeyDownCode(uint32_t code) override {
        char kb[32];
        XQueryKeymap(dpy_, kb);
        return (kb[code / 8] & (1 << (code % 8))) != 0;
    }

    void flush() override {
        if (dpy_) XFlush(dpy_);
    }

    void shutdown() override {
        if (dpy_) {
            XCloseDisplay(dpy_);
            dpy_ = nullptr;
        }
    }

    const char* name() const override { return "X11"; }

private:
    Display* dpy_          = nullptr;
    Window   root_         = 0;
    Window   captureTarget_ = 0;
    int      screenW_      = 0;
    int      screenH_      = 0;
};

std::unique_ptr<DisplayBackend> createX11Backend() {
    return std::make_unique<X11Backend>();
}

#pragma once
// ─────────────────────────────────────────────────────────────────────────────
//  display_backend.h — Abstract interface for display server operations
//
//  This allows the bot to work on both X11 and Wayland by swapping backends
//  at runtime. The three core operations are:
//    1) Screen pixel capture (for note detection)
//    2) Fake key press/release (for playing notes)
//    3) Key state query (for F8 toggle detection)
//
//  Overlay windows are handled separately by GLFW (works on both X11/Wayland).
// ─────────────────────────────────────────────────────────────────────────────

#include <string>
#include <vector>
#include <cstdint>
#include <memory>

// Raw pixel data from a captured screen region
struct CapturedImage {
    std::vector<uint8_t> pixels;  // RGBA or BGRA, 4 bytes per pixel
    int width  = 0;
    int height = 0;
    bool valid  = false;

    // Extract RGB from a pixel at (col, row)
    void getPixelRGB(int col, int row, int& r, int& g, int& b) const {
        if (!valid || col < 0 || col >= width || row < 0 || row >= height) {
            r = g = b = 0;
            return;
        }
        int idx = (row * width + col) * 4;
        // PPM from grim is RGB; X11 XGetImage is BGRA — we normalize to RGB in capture
        r = pixels[idx + 0];
        g = pixels[idx + 1];
        b = pixels[idx + 2];
    }
};

// Abstract display backend
class DisplayBackend {
public:
    virtual ~DisplayBackend() = default;

    // Initialize the backend. Returns false on failure.
    virtual bool init() = 0;

    // Get screen dimensions
    virtual int screenWidth()  const = 0;
    virtual int screenHeight() const = 0;

    // Capture a rectangular region of the screen.
    // Returns a CapturedImage with pixels in RGB format (4 bytes per pixel, A ignored).
    virtual CapturedImage captureRegion(int x, int y, int w, int h) = 0;

    // Simulate a key press or release.
    //   keyName: X11 keysym name like "d", "f", "j", "k", "F8"
    //   press:   true = key down, false = key up
    virtual void fakeKey(const std::string& keyName, bool press) = 0;

    // Force key up (double-tap release for safety)
    virtual void forceKeyUp(const std::string& keyName) = 0;

    // Query if a key is currently held down.
    virtual bool isKeyDown(const std::string& keyName) = 0;

    // Resolve a key name to an internal code (for repeated use)
    virtual uint32_t resolveKey(const std::string& keyName) = 0;

    // Simulate key using pre-resolved code
    virtual void fakeKeyCode(uint32_t code, bool press) = 0;
    virtual void forceKeyUpCode(uint32_t code) = 0;
    virtual bool isKeyDownCode(uint32_t code) = 0;

    // Flush/sync display
    virtual void flush() = 0;

    // Cleanup
    virtual void shutdown() = 0;

    // Backend name for logging
    virtual const char* name() const = 0;
};

// Count white and tail pixels in a captured image
inline void countPixelsFromCapture(const CapturedImage& img, int wt, int tmin, int tmax,
                                    int& whiteOut, int& tailOut) {
    whiteOut = tailOut = 0;
    if (!img.valid) return;
    for (int row = 0; row < img.height; row++) {
        for (int col = 0; col < img.width; col++) {
            int r, g, b;
            img.getPixelRGB(col, row, r, g, b);
            if (r > wt && g > wt && b > wt) whiteOut++;
            else if (r > tmin && g > tmin && b > tmin &&
                     r < tmax && g < tmax && b < tmax) tailOut++;
        }
    }
}

// Factory: detect session type and create the appropriate backend
std::unique_ptr<DisplayBackend> createBackend();
std::unique_ptr<DisplayBackend> createX11Backend();
std::unique_ptr<DisplayBackend> createWaylandBackend();

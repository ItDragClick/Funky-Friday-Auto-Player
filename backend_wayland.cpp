// ─────────────────────────────────────────────────────────────────────────────
//  backend_wayland.cpp — Wayland display backend implementation
//
//  Wayland's security model prevents direct screen capture and key injection.
//  This backend uses the following tools that work on Wayland:
//
//    Screen capture:   grim (Wayland-native screenshot tool)
//                      Captures a region to a raw PPM pipe for pixel analysis.
//
//    Key simulation:   ydotool (uinput-based, works on both X11 and Wayland)
//                      Requires ydotoold daemon running with uinput access.
//
//    Key state query:  /dev/input via libevdev (reads keyboard state directly)
//                      Requires read access to /dev/input/event* devices.
//
//  Dependencies (install on your distro):
//    Arch:    sudo pacman -S grim ydotool libevdev
//    Fedora:  sudo dnf install grim ydotool libevdev
//    Ubuntu:  sudo apt install grim ydotool libevdev-dev
//
//  Setup:
//    - Start ydotoold:  sudo ydotoold &
//    - Or via systemd:  sudo systemctl enable --now ydotool
//    - For /dev/input access: add user to 'input' group
//          sudo usermod -aG input $USER
//      Then log out and back in.
// ─────────────────────────────────────────────────────────────────────────────

#include "display_backend.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <array>
#include <sstream>
#include <iostream>
#include <fstream>
#include <thread>
#include <chrono>
#include <algorithm>
#include <map>
#include <dirent.h>
#include <unistd.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>

// ─────────────────────────────────────────────
//  Key name → Linux input event code mapping
// ─────────────────────────────────────────────
static const std::map<std::string, int> KEY_MAP = {
    // Letters
    {"a", KEY_A}, {"b", KEY_B}, {"c", KEY_C}, {"d", KEY_D},
    {"e", KEY_E}, {"f", KEY_F}, {"g", KEY_G}, {"h", KEY_H},
    {"i", KEY_I}, {"j", KEY_J}, {"k", KEY_K}, {"l", KEY_L},
    {"m", KEY_M}, {"n", KEY_N}, {"o", KEY_O}, {"p", KEY_P},
    {"q", KEY_Q}, {"r", KEY_R}, {"s", KEY_S}, {"t", KEY_T},
    {"u", KEY_U}, {"v", KEY_V}, {"w", KEY_W}, {"x", KEY_X},
    {"y", KEY_Y}, {"z", KEY_Z},
    // Numbers
    {"0", KEY_0}, {"1", KEY_1}, {"2", KEY_2}, {"3", KEY_3},
    {"4", KEY_4}, {"5", KEY_5}, {"6", KEY_6}, {"7", KEY_7},
    {"8", KEY_8}, {"9", KEY_9},
    // Function keys
    {"F1", KEY_F1}, {"F2", KEY_F2}, {"F3", KEY_F3}, {"F4", KEY_F4},
    {"F5", KEY_F5}, {"F6", KEY_F6}, {"F7", KEY_F7}, {"F8", KEY_F8},
    {"F9", KEY_F9}, {"F10", KEY_F10}, {"F11", KEY_F11}, {"F12", KEY_F12},
    // Special
    {"space", KEY_SPACE}, {"Space", KEY_SPACE},
    {"Return", KEY_ENTER}, {"Escape", KEY_ESC},
    {"Tab", KEY_TAB}, {"BackSpace", KEY_BACKSPACE},
    {"Left", KEY_LEFT}, {"Right", KEY_RIGHT}, {"Up", KEY_UP}, {"Down", KEY_DOWN},
    {"Shift_L", KEY_LEFTSHIFT}, {"Shift_R", KEY_RIGHTSHIFT},
    {"Control_L", KEY_LEFTCTRL}, {"Control_R", KEY_RIGHTCTRL},
    {"Alt_L", KEY_LEFTALT}, {"Alt_R", KEY_RIGHTALT},
};

static int keyNameToLinuxCode(const std::string& name) {
    auto it = KEY_MAP.find(name);
    if (it != KEY_MAP.end()) return it->second;
    // Fallback: single lowercase letter
    if (name.size() == 1 && name[0] >= 'a' && name[0] <= 'z') {
        return KEY_A + (name[0] - 'a');
    }
    return -1;
}

// ─────────────────────────────────────────────
//  Find keyboard /dev/input/event* device
// ─────────────────────────────────────────────
static int findKeyboardDevice() {
    // Try to find a keyboard in /dev/input/
    DIR* dir = opendir("/dev/input");
    if (!dir) return -1;

    struct dirent* entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (strncmp(entry->d_name, "event", 5) != 0) continue;

        std::string path = std::string("/dev/input/") + entry->d_name;
        int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;

        // Check if this device has keyboard capabilities
        unsigned long evbit[((EV_MAX + 7) / 8 + sizeof(unsigned long) - 1) / sizeof(unsigned long)] = {};
        if (ioctl(fd, EVIOCGBIT(0, sizeof(evbit)), evbit) >= 0) {
            // Check for EV_KEY
            if (evbit[EV_KEY / (8 * sizeof(unsigned long))] & (1UL << (EV_KEY % (8 * sizeof(unsigned long))))) {
                // Check if it has actual letter keys (not just a mouse)
                unsigned long keybit[((KEY_MAX + 7) / 8 + sizeof(unsigned long) - 1) / sizeof(unsigned long)] = {};
                if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybit)), keybit) >= 0) {
                    // Check for KEY_A as a proxy for "this is a keyboard"
                    if (keybit[KEY_A / (8 * sizeof(unsigned long))] & (1UL << (KEY_A % (8 * sizeof(unsigned long))))) {
                        closedir(dir);
                        return fd;  // Found a keyboard
                    }
                }
            }
        }
        close(fd);
    }
    closedir(dir);
    return -1;
}

// ─────────────────────────────────────────────
//  Run a command and capture stdout as bytes
// ─────────────────────────────────────────────
static bool runCommandBytes(const std::string& cmd, std::vector<uint8_t>& output, size_t maxBytes = 16 * 1024 * 1024) {
    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe) return false;
    output.clear();
    output.reserve(4096);
    uint8_t buf[4096];
    while (output.size() < maxBytes) {
        size_t n = fread(buf, 1, sizeof(buf), pipe);
        if (n == 0) break;
        output.insert(output.end(), buf, buf + n);
    }
    int status = pclose(pipe);
    return status == 0;
}

// ─────────────────────────────────────────────
//  Run a command and capture stdout as string
// ─────────────────────────────────────────────
static std::string runCommandStr(const std::string& cmd) {
    std::array<char, 256> buf;
    std::string result;
    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe) return "";
    while (fgets(buf.data(), buf.size(), pipe)) result += buf.data();
    pclose(pipe);
    // Trim trailing newline
    while (!result.empty() && (result.back() == '\n' || result.back() == '\r'))
        result.pop_back();
    return result;
}

// ─────────────────────────────────────────────
//  Parse PPM (P6) data into RGBA pixels
// ─────────────────────────────────────────────
static bool parsePPM(const std::vector<uint8_t>& data, int expectedW, int expectedH,
                     std::vector<uint8_t>& rgba) {
    // PPM P6 format: "P6\n<width> <height>\n<maxval>\n<binary RGB data>"
    if (data.size() < 10) return false;
    if (data[0] != 'P' || data[1] != '6') return false;

    // Find header end (3 newlines: after P6, after WxH, after maxval)
    int nlCount = 0;
    size_t headerEnd = 0;
    for (size_t i = 0; i < data.size() && nlCount < 3; i++) {
        if (data[i] == '#') {
            // Skip comment line
            while (i < data.size() && data[i] != '\n') i++;
        }
        if (data[i] == '\n') nlCount++;
        headerEnd = i + 1;
    }

    size_t pixelBytes = data.size() - headerEnd;
    int totalPixels = expectedW * expectedH;
    if ((int)pixelBytes < totalPixels * 3) return false;

    rgba.resize(totalPixels * 4);
    const uint8_t* src = data.data() + headerEnd;
    for (int i = 0; i < totalPixels; i++) {
        rgba[i * 4 + 0] = src[i * 3 + 0];  // R
        rgba[i * 4 + 1] = src[i * 3 + 1];  // G
        rgba[i * 4 + 2] = src[i * 3 + 2];  // B
        rgba[i * 4 + 3] = 255;              // A
    }
    return true;
}


class WaylandBackend : public DisplayBackend {
public:
    ~WaylandBackend() override { shutdown(); }

    bool init() override {
        // Check that grim is available
        if (system("which grim > /dev/null 2>&1") != 0) {
            std::cerr << "[Wayland] ERROR: 'grim' not found. Install it:\n"
                      << "  Arch:   sudo pacman -S grim\n"
                      << "  Fedora: sudo dnf install grim\n"
                      << "  Ubuntu: sudo apt install grim\n";
            return false;
        }

        // Check that ydotool is available
        if (system("which ydotool > /dev/null 2>&1") != 0) {
            std::cerr << "[Wayland] ERROR: 'ydotool' not found. Install it:\n"
                      << "  Arch:   sudo pacman -S ydotool\n"
                      << "  Fedora: sudo dnf install ydotool\n"
                      << "  Ubuntu: sudo apt install ydotool\n"
                      << "  Also start the daemon: sudo systemctl enable --now ydotool\n";
            return false;
        }

        // Get screen resolution via wlr-randr or swaymsg or fallback
        detectScreenSize();

        // Open keyboard device for key state queries
        kbFd_ = findKeyboardDevice();
        if (kbFd_ < 0) {
            std::cerr << "[Wayland] WARNING: Cannot open /dev/input for key queries.\n"
                      << "  Add yourself to the 'input' group: sudo usermod -aG input $USER\n"
                      << "  Then log out and back in.\n"
                      << "  F8 toggle detection will be disabled.\n";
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

        // Use grim to capture a region, output as PPM to stdout
        // grim -g "X,Y WxH" -t ppm -
        char cmd[256];
        snprintf(cmd, sizeof(cmd),
                 "grim -g \"%d,%d %dx%d\" -t ppm - 2>/dev/null",
                 x, y, w, h);

        std::vector<uint8_t> ppmData;
        if (!runCommandBytes(cmd, ppmData)) return result;

        std::vector<uint8_t> rgba;
        if (!parsePPM(ppmData, w, h, rgba)) return result;

        result.width  = w;
        result.height = h;
        result.pixels = std::move(rgba);
        result.valid  = true;
        return result;
    }

    void fakeKey(const std::string& keyName, bool press) override {
        int code = keyNameToLinuxCode(keyName);
        if (code < 0) return;
        fakeKeyCode((uint32_t)code, press);
    }

    void forceKeyUp(const std::string& keyName) override {
        int code = keyNameToLinuxCode(keyName);
        if (code < 0) return;
        forceKeyUpCode((uint32_t)code);
    }

    bool isKeyDown(const std::string& keyName) override {
        int code = keyNameToLinuxCode(keyName);
        if (code < 0) return false;
        return isKeyDownCode((uint32_t)code);
    }

    uint32_t resolveKey(const std::string& keyName) override {
        int code = keyNameToLinuxCode(keyName);
        return (code >= 0) ? (uint32_t)code : 0;
    }

    void fakeKeyCode(uint32_t code, bool press) override {
        // ydotool key <code>:1 (press) or <code>:0 (release)
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "ydotool key %u:%d 2>/dev/null", code, press ? 1 : 0);
        system(cmd);
    }

    void forceKeyUpCode(uint32_t code) override {
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "ydotool key %u:0 2>/dev/null", code);
        system(cmd);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        system(cmd);
    }

    bool isKeyDownCode(uint32_t code) override {
        if (kbFd_ < 0) return false;

        // Use EVIOCGKEY ioctl to query key state
        unsigned long keyState[((KEY_MAX + 7) / 8 + sizeof(unsigned long) - 1) / sizeof(unsigned long)] = {};
        if (ioctl(kbFd_, EVIOCGKEY(sizeof(keyState)), keyState) < 0) return false;

        return (keyState[code / (8 * sizeof(unsigned long))] &
                (1UL << (code % (8 * sizeof(unsigned long))))) != 0;
    }

    void flush() override {
        // No-op on Wayland — ydotool flushes immediately
    }

    void shutdown() override {
        if (kbFd_ >= 0) {
            close(kbFd_);
            kbFd_ = -1;
        }
    }

    const char* name() const override { return "Wayland"; }

private:
    int screenW_ = 1920;
    int screenH_ = 1080;
    int kbFd_    = -1;

    void detectScreenSize() {
        // Try wlr-randr first (sway, hyprland, etc.)
        std::string out = runCommandStr("wlr-randr 2>/dev/null | grep -oP '\\d+x\\d+' | head -1");
        if (parseResolution(out)) return;

        // Try swaymsg
        out = runCommandStr("swaymsg -t get_outputs 2>/dev/null | grep -oP '\"current_mode\":\\{\"width\":\\K\\d+' | head -1");
        if (!out.empty()) {
            std::string h = runCommandStr("swaymsg -t get_outputs 2>/dev/null | grep -oP '\"height\":\\K\\d+' | head -1");
            try {
                screenW_ = std::stoi(out);
                screenH_ = std::stoi(h);
                return;
            } catch(...) {}
        }

        // Try xdpyinfo via XWayland
        out = runCommandStr("xdpyinfo 2>/dev/null | grep dimensions | awk '{print $2}'");
        if (parseResolution(out)) return;

        // Try GNOME/KDE via DBus
        out = runCommandStr("gnome-randr 2>/dev/null | grep -oP '\\d+x\\d+' | head -1");
        if (parseResolution(out)) return;

        // Fallback: read from /sys
        out = runCommandStr("cat /sys/class/drm/card*/modes 2>/dev/null | head -1");
        if (parseResolution(out)) return;

        // Ultimate fallback
        screenW_ = 1920;
        screenH_ = 1080;
        std::cerr << "[Wayland] WARNING: Could not detect screen resolution, defaulting to 1920x1080\n";
    }

    bool parseResolution(const std::string& s) {
        auto xpos = s.find('x');
        if (xpos == std::string::npos) return false;
        try {
            screenW_ = std::stoi(s.substr(0, xpos));
            screenH_ = std::stoi(s.substr(xpos + 1));
            return screenW_ > 0 && screenH_ > 0;
        } catch(...) {
            return false;
        }
    }
};

std::unique_ptr<DisplayBackend> createWaylandBackend() {
    return std::make_unique<WaylandBackend>();
}

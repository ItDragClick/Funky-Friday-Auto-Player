// ─────────────────────────────────────────────────────────────────────────────
//  backend_factory.cpp — Auto-detect display server and create backend
// ─────────────────────────────────────────────────────────────────────────────

#include "display_backend.h"
#include <cstdlib>
#include <cstring>
#include <iostream>

std::unique_ptr<DisplayBackend> createBackend() {
    // Check XDG_SESSION_TYPE environment variable
    const char* sessionType = getenv("XDG_SESSION_TYPE");
    // Check WAYLAND_DISPLAY as fallback
    const char* waylandDisplay = getenv("WAYLAND_DISPLAY");

    bool isWayland = false;
    if (sessionType && strcmp(sessionType, "wayland") == 0) {
        isWayland = true;
    } else if (waylandDisplay && strlen(waylandDisplay) > 0) {
        isWayland = true;
    }

    // Allow override via env var: RHYTHMBOT_BACKEND=x11 or RHYTHMBOT_BACKEND=wayland
    const char* override = getenv("RHYTHMBOT_BACKEND");
    if (override) {
        if (strcmp(override, "x11") == 0) {
            std::cout << "[Backend] Forced X11 via RHYTHMBOT_BACKEND\n";
            auto backend = createX11Backend();
            if (backend->init()) return backend;
            std::cerr << "[Backend] X11 init failed!\n";
            return nullptr;
        } else if (strcmp(override, "wayland") == 0) {
            std::cout << "[Backend] Forced Wayland via RHYTHMBOT_BACKEND\n";
            auto backend = createWaylandBackend();
            if (backend->init()) return backend;
            std::cerr << "[Backend] Wayland init failed!\n";
            return nullptr;
        }
    }

    if (isWayland) {
        std::cout << "[Backend] Detected Wayland session, using Wayland backend\n";
        auto backend = createWaylandBackend();
        if (backend->init()) return backend;

        // Fallback: try X11 (XWayland might be available)
        std::cerr << "[Backend] Wayland backend failed, trying XWayland fallback...\n";
        auto x11 = createX11Backend();
        if (x11->init()) {
            std::cout << "[Backend] Using XWayland fallback\n";
            return x11;
        }
        std::cerr << "[Backend] All backends failed!\n";
        return nullptr;
    } else {
        std::cout << "[Backend] Detected X11 session, using X11 backend\n";
        auto backend = createX11Backend();
        if (backend->init()) return backend;
        std::cerr << "[Backend] X11 init failed!\n";
        return nullptr;
    }
}

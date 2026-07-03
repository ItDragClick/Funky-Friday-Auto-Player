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

Display* display_ptr = nullptr;
KeyCode current_keycode = 0;

void handle_exit(int sig) {
    if (display_ptr && current_keycode != 0) {
        XTestFakeKeyEvent(display_ptr, current_keycode, False, CurrentTime);
        XFlush(display_ptr);
        XCloseDisplay(display_ptr);
    }
    cout << "\nDebug stopped.\n";
    exit(0);
}

int main(int argc, char* argv[]) {
    if (argc < 4) {
        cout << "Usage: ./debug <x> <y> <height>\n";
        cout << "Example: ./debug 658 938 50\n";
        return 1;
    }

    int x = stoi(argv[1]);
    int y = stoi(argv[2]);
    int height = stoi(argv[3]);

    Display* display = XOpenDisplay(NULL);
    if (!display) {
        cout << "Error: Cannot open display.\n";
        return 1;
    }
    display_ptr = display;
    Window root = DefaultRootWindow(display);
    signal(SIGINT, handle_exit);

    cout << "=== DEBUG MODE ===\n";
    cout << "Scanning x=" << x << " y=" << (y - height) << " to y=" << y << "\n";
    cout << "Will print pixel info every 200ms. Move a hold note tail over the scan zone.\n";
    cout << "Press Ctrl+C to stop.\n\n";

    int frame = 0;
    while (true) {
        XImage* image = XGetImage(display, root, x, y - height, 1, height, AllPlanes, ZPixmap);
        if (!image) continue;

        int max_r = 0, max_g = 0, max_b = 0;
        int bright_count = 0;
        int mid_count = 0;
        int dark_count = 0;

        for (int i = 0; i < height; i++) {
            unsigned long pixel = XGetPixel(image, 0, i);
            int r = (pixel & 0xFF0000) >> 16;
            int g = (pixel & 0x00FF00) >> 8;
            int b = (pixel & 0x0000FF);
            if (r > max_r) max_r = r;
            if (g > max_g) max_g = g;
            if (b > max_b) max_b = b;

            int brightness = (r + g + b) / 3;
            if (brightness > 180) bright_count++;
            else if (brightness > 40) mid_count++;
            else dark_count++;
        }
        XDestroyImage(image);

        frame++;
        // Print every ~200ms (200 frames at 1ms sleep)
        if (frame % 200 == 0) {
            cout << "MaxRGB=(" << max_r << "," << max_g << "," << max_b << ")"
                 << "  Bright=" << bright_count
                 << "  Mid=" << mid_count
                 << "  Dark=" << dark_count
                 << "\n";
        }

        this_thread::sleep_for(chrono::milliseconds(1));
    }

    return 0;
}
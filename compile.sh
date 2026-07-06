#!/bin/bash
# RhythmBot UI - Universal Compile Script (X11 + Wayland)
# Run this from the folder containing appui.cpp and the imgui/ files

echo "Compiling RhythmBot UI (X11 + Wayland)..."

g++ appui.cpp \
    backend_x11.cpp \
    backend_wayland.cpp \
    backend_factory.cpp \
    backends/imgui_impl_glfw.cpp \
    backends/imgui_impl_opengl3.cpp \
    imgui.cpp \
    imgui_draw.cpp \
    imgui_tables.cpp \
    imgui_widgets.cpp \
    -o botui \
    -std=c++17 \
    -I. \
    -lX11 -lXtst -lXcomposite \
    -lGL \
    $(pkg-config --cflags --libs glfw3) \
    -pthread \
    -O2

if [ $? -eq 0 ]; then
    echo "✓ Build successful! Run with: ./botui"
    echo ""
    echo "The app auto-detects X11 or Wayland."
    echo "Override with: RHYTHMBOT_BACKEND=x11 ./botui"
    echo "           or: RHYTHMBOT_BACKEND=wayland ./botui"
    echo ""
    echo "Wayland requirements:"
    echo "  1) grim     — screenshot tool"
    echo "  2) ydotool  — key simulation (+ ydotoold daemon running)"
    echo "  3) input group membership for F8 toggle"
else
    echo "✗ Build failed."
    echo ""
    echo "Required packages:"
    echo "  Ubuntu/Debian:"
    echo "    sudo apt install libglfw3-dev libgl-dev libx11-dev libxtst-dev libxcomposite-dev"
    echo "  Fedora:"
    echo "    sudo dnf install glfw-devel mesa-libGL-devel libX11-devel libXtst-devel libXcomposite-devel"
    echo "  Arch:"
    echo "    sudo pacman -S glfw-x11 mesa libx11 libxtst libxcomposite"
    echo ""
    echo "For Wayland support, also install:"
    echo "    grim ydotool"
fi
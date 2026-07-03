#!/bin/bash
# RhythmBot UI - Compile Script
# Run this from the folder containing appui.cpp and the imgui/ files

echo "Compiling RhythmBot UI..."

g++ appui.cpp \
    backends/imgui_impl_glfw.cpp \
    backends/imgui_impl_opengl3.cpp \
    imgui.cpp \
    imgui_draw.cpp \
    imgui_tables.cpp \
    imgui_widgets.cpp \
    -o botui_2 \
    -std=c++17 \
    -I. \
    -lX11 -lXtst -lXcomposite \
    -lGL \
    $(pkg-config --cflags --libs glfw3) \
    -pthread \
    -O2

if [ $? -eq 0 ]; then
    echo "✓ Build successful! Run with: ./botui"
else
    echo "✗ Build failed."
    echo ""
    echo "If missing GLFW: sudo apt install libglfw3-dev   (Ubuntu)"
    echo "                  sudo dnf install glfw-devel      (Fedora)"
    echo "If missing GL:    sudo apt install libgl-dev"
fi
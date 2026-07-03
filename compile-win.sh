x86_64-w64-mingw32-g++ appui.cpp \
    backends/imgui_impl_glfw.cpp \
    backends/imgui_impl_opengl3.cpp \
    imgui.cpp imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp \
    -o botui.exe \
    -std=c++17 -I. -O2 \
    -lglfw3 -lopengl32 -lgdi32 -luser32 -static
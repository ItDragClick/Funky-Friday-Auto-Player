# RhythmBot – Funky Friday Auto Player

**Pixel‑perfect automation for rhythm‑game charts (e.g. Funky Friday on Roblox).**

---

## 📖 What It Does
- Captures a tiny region of the screen using X11.
- Counts bright (white) pixels to detect a *note head*.
- Counts gray pixels to detect a *tail* for holds.
- Sends the appropriate key press (`XTest`) so the game thinks you tapped the key.
- Shows two tiny overlay windows (gray → blue/red/yellow) that track the scan zones.

---

## ✨ Features
- **Multiple lanes** – each lane has its own key and screen coordinates.
- **Live UI** built with Dear ImGui – edit positions, thresholds, start/stop lanes, view per‑lane logs.
- **Global & per‑lane settings** (brightness, scan widths, cooldowns) adjustable at runtime.
- **Presets** – save `preset_<name>.cfg` for different songs/maps and load instantly.
- **Auto‑save** – `rhythmbot.cfg` is written on exit and loaded on start.

---

## 📦 Requirements
| Dependency | Reason |
|------------|--------|
| Linux with X11 (not Wayland) | Uses `XGetImage`, `XTest`, `XComposite` |
| `g++` (C++17) | Compile the source |
| `libx11-dev`, `libxtst-dev`, `libxcomposite-dev` | X11 primitives |
| `libgl1-mesa-dev`, `libglfw3-dev`, `pkg-config` | OpenGL 3.3 + ImGui back‑ends |
| `make` (optional) | Convenience |

---

## 🛠️ Build & Install
```bash
# 1️⃣ Clone (you already have it)
# git clone git@github.com:ItDragClick/Funky-Friday-Auto-Player.git
cd Funky-Friday-Auto-Player

# 2️⃣ Install dependencies (Ubuntu example)
sudo apt-get update
sudo apt-get install build-essential libx11-dev libxtst-dev \
    libxcomposite-dev libgl1-mesa-dev libglfw3-dev pkg-config

# 3️⃣ Compile (the command is also printed in the UI → About tab)
g++ appui.cpp backends/imgui_impl_glfw.cpp backends/imgui_impl_opengl3.cpp \
    imgui.cpp imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp \
    -o botui -std=c++17 -I. -lX11 -lXtst -lXcomposite -lGL \
    $(pkg-config --cflags --libs glfw3) -pthread -O2

# 4️⃣ Run
./botui
```
The ImGui window **RhythmBot Control (v2.1)** should appear.

---

## ▶️ Running & Controls
| UI Element / Key | Action |
|------------------|--------|
| **▶ START ALL** (top‑right) | Launch every enabled lane |
| **⏹ STOP ALL** | Terminate all lanes |
| **F8** (while the game window has focus) | Pause / resume *all* lanes |
| **+ Add Lane** (Lanes tab) | Append a new lane with default values |
| **X** button on a lane card | Remove that lane (after the current frame) |
| **Start / Stop** button on a lane | Control a single lane |
| **Save rhythmbot.cfg** / **Load rhythmbot.cfg** (Config tab) | Persist or restore the whole configuration |
| **Save Preset** / **Load** (Config tab) | Store / retrieve named presets |

The overlay windows change colour:
- **Gray** – bot paused or lane disabled
- **Blue** – lane active but idle
- **Red** – press detected (key held down)
- **Yellow** – hold‑zone active (tail detected)

---

## ⚙️ Configuration (settings)
The file `rhythmbot.cfg` (or any `preset_*.cfg`) is an INI file with two sections.

### `[settings]` – global thresholds
```ini
[settings]
whiteThreshold=200        ; min RGB component for a pixel to count as “white”
tailMin=100              ; min gray brightness for tail detection
tailMax=210              ; max gray brightness for tail detection
pressWhiteReq=10         ; white pixel count required to trigger a press
holdTailReq=8            ; gray pixel count required to keep a hold
spamCooldownMs=50       ; ms between repeated taps while holding
keyTapDelayMs=8          ; pause between key‑up and next key-down on a retap
darkFramesToRelease=8   ; consecutive dark frames before releasing a hold
holdAbove=200            ; pixels above the hit‑circle for the hold zone
holdBelow=80             ; pixels below the hit‑circle for the hold zone
pressScanWidth=20        ; width of the press‑scan strip (px)
holdScanWidth=30         ; width of the hold‑scan strip (px)
```
All values are **atomic ints**, so they can be edited live from the *Settings* tab.

### `[laneX]` – per‑lane configuration (X = 0,1,2…)
```ini
[lane0]
key=d          ; key to send (single character)
x=698          ; screen X coordinate (center of the note head)
y=988          ; screen Y coordinate (center of the note head)
enabled=1     ; 1 = active, 0 = ignored
```
Add or edit lanes in the **Lanes** tab; changes apply immediately.

---

### 🎮 Quick start for a new song
1. Open the game and make sure the hit‑circles are visible.
2. In the **Lanes** tab click **+ Add Lane** for each column you need.
3. Edit each lane’s `x`/`y` to match the centre of the note‑head (use a screen‑capture tool to read pixel values).
4. Optionally change the `key` for each lane.
5. Click **▶ START ALL**.
6. Press **F8** to pause/resume while you play.
7. When you’re happy with the settings, give the configuration a name and click **Save Preset** for future use.

Enjoy the automation! 🎶

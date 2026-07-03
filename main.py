import tkinter as tk
import pyautogui
import threading
import time
import argparse
import mss
from pynput import keyboard

# Thresholds
WHITE_THRESHOLD = 230 
GRAY_THRESHOLD = 60 

# For ultra-fast "Real Game" maps:
SPAM_COOLDOWN = 0.0 # Lowered to allow ~33 taps per second for extreme spams!
KEY_TAP_DELAY = 0.001 # 5ms is lightning fast for the game engine to register

class SingleBotOverlay:
    def __init__(self, x, y, key, scan_height, toggle_key):
        self.x = x
        self.y = y
        self.key = key
        self.scan_height = scan_height
        self.toggle_key = toggle_key
        
        # Setup UI
        self.root = tk.Tk()
        self.root.withdraw()
        
        # --- THE SCANNING HITBOX ---
        self.dot = tk.Toplevel(self.root)
        self.dot.overrideredirect(True)
        self.dot.attributes("-topmost", True)
        
        # FIX: Shifted the visual line 10 pixels to the LEFT (self.x - 10)
        # This prevents the bot from scanning its own blue UI!
        self.dot.geometry(f"4x{self.scan_height}+{self.x-10}+{self.y-self.scan_height}") 
        self.dot.configure(bg="gray") # Start gray to indicate PAUSED

        # State trackers
        self.is_holding = False
        self.last_state = "DARK"
        self.last_press_time = 0 
        self.is_active = False # NEW: Start the bot PAUSED
        
        # NEW: Global keyboard listener for the toggle button
        self.listener = keyboard.Listener(on_press=self.on_press)
        self.listener.start()
        
        # Run logic thread
        self.running = True
        self.thread = threading.Thread(target=self.bot_logic, daemon=True)
        self.thread.start()
        
        self.root.mainloop()

    # NEW: Listen for the toggle key
    def on_press(self, key):
        try:
            if hasattr(key, 'name') and key.name == self.toggle_key:
                self.toggle_active()
            elif hasattr(key, 'char') and key.char == self.toggle_key:
                self.toggle_active()
        except Exception:
            pass

    # NEW: Switch between playing and paused
    def toggle_active(self):
        self.is_active = not self.is_active
        if self.is_active:
            print(f"\n[{self.key.upper()}] ▶️ RESUMED")
            self.root.after(0, self.change_color, "blue")
        else:
            print(f"\n[{self.key.upper()}] ⏸️ PAUSED")
            self.root.after(0, self.change_color, "gray")
            if self.is_holding:
                pyautogui.keyUp(self.key)
                self.is_holding = False

    # Thread-safe UI update
    def change_color(self, color):
        self.dot.configure(bg=color)

    def bot_logic(self):
        print(f"[{self.key.upper()}] Hitbox Bot started at ({self.x}, {self.y}) | Height: {self.scan_height}px")
        print(f"[{self.key.upper()}] ⚠️ STATUS: PAUSED. Press '{self.toggle_key.upper()}' to start/stop the bot!")
        
        # Define a tall vertical bounding box for mss to catch fast/teleporting notes
        monitor = {
            "top": self.y - self.scan_height, 
            "left": self.x, 
            "width": 1, 
            "height": self.scan_height
        }
        
        with mss.mss() as sct:
            while self.running:
                # NEW: If paused, sleep and do not scan the screen
                if not self.is_active:
                    time.sleep(0.1)
                    continue

                img = sct.grab(monitor)
                
                raw = img.bgra
                has_white = False
                has_gray = False
                
                for i in range(0, len(raw), 4):
                    # BGRA: Blue, Green, Red, Alpha
                    b, g, r = raw[i], raw[i+1], raw[i+2]
                    
                    # FIX: Strictly require ALL channels to be bright (True White / True Gray)
                    # This prevents random bright background colors from triggering a press
                    if r > WHITE_THRESHOLD and g > WHITE_THRESHOLD and b > WHITE_THRESHOLD:
                        has_white = True
                        break # Found white, highest priority, stop checking!
                    elif r > GRAY_THRESHOLD and g > GRAY_THRESHOLD and b > GRAY_THRESHOLD:
                        has_gray = True
                
                # Determine state of the entire box
                if has_white:
                    current_state = "WHITE"
                elif has_gray:
                    current_state = "GRAY"
                else:
                    current_state = "DARK"
                    
                now = time.time()
                    
                if not self.is_holding:
                    if current_state == "WHITE":
                        self.is_holding = True
                        self.root.after(0, self.change_color, "red")
                        pyautogui.keyDown(self.key)
                        self.last_press_time = now
                        
                else:
                    if current_state == "DARK":
                        self.is_holding = False
                        self.root.after(0, self.change_color, "blue")
                        pyautogui.keyUp(self.key)
                        
                    elif current_state == "WHITE":
                        is_gap = (self.last_state == "GRAY" or self.last_state == "DARK")
                        is_timeout = (now - self.last_press_time) > SPAM_COOLDOWN
                        
                        if is_gap or is_timeout:
                            self.root.after(0, self.change_color, "green") 
                            pyautogui.keyUp(self.key)
                            time.sleep(KEY_TAP_DELAY) # 15ms force release
                            pyautogui.keyDown(self.key)
                            self.last_press_time = time.time()
                            self.root.after(0, self.change_color, "red")
                        
                self.last_state = current_state
                time.sleep(0.001) 

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Run a single-button rhythm bot.")
    parser.add_argument("--x", type=int, required=True, help="X coordinate")
    parser.add_argument("--y", type=int, required=True, help="Y coordinate")
    parser.add_argument("--key", type=str, required=True, help="Key to press")
    parser.add_argument("--height", type=int, default=50, help="How tall the scanner is (default 50px)")
    parser.add_argument("--toggle", type=str, default="f8", help="Key to pause/resume the bot (default f8)")
    
    args = parser.parse_args()
    
    try:
        SingleBotOverlay(args.x, args.y, args.key, args.height, args.toggle)
    except KeyboardInterrupt:
        print(f"\n[{args.key.upper()}] Bot stopped.")
        pyautogui.keyUp(args.key)
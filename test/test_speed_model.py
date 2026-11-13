"""Tests for the MouseMode pointer speed model (pc_side_py/modes.py).

Run from the repo root:
    .\\pc_side_py\\venv\\Scripts\\python.exe test\\test_speed_model.py

Pointer movement used to be `pixels = deflection * speed` per frame, which made
the cursor travel three times further over the USB link (~110 fps) than over
Bluetooth (~30 fps) for the same stick push. The model must be time-based:
pixels per second, so the feel is the same on either link.
"""
import os
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PC_SIDE = os.path.join(REPO, "pc_side_py")
sys.path.insert(0, PC_SIDE)
os.chdir(PC_SIDE)  # the controller loads config.json by relative path

import pyautogui

MOVES = []
pyautogui.moveRel = lambda x, y=None, **kwargs: MOVES.append((x, y))
pyautogui.click = lambda *a, **k: None
pyautogui.scroll = lambda *a, **k: None
pyautogui.press = lambda *a, **k: None
pyautogui.hotkey = lambda *a, **k: None

from controller import JoystickController
from modes import MouseMode


class FakeSerial:
    def __init__(self):
        self.buf = bytearray()
        self.written = []

    @property
    def in_waiting(self):
        return 0

    def read(self, size=1):
        return b""

    def readline(self):
        return b""

    def reset_input_buffer(self):
        pass

    def write(self, data):
        self.written.append(data)
        return len(data)


def make_mouse_mode():
    ctrl = JoystickController(FakeSerial())
    ctrl.CENTER_X = 2048
    ctrl.CENTER_Y = 2048
    ctrl.current_mode_idx = 0
    MOVES.clear()
    return ctrl.modes[0], ctrl


def total_movement():
    return sum(abs(m[0]) + abs(m[1]) for m in MOVES)


def run_one_second(deflection, fps):
    """Feed one second of frames at a fixed deflection; return pixels moved."""
    mode, _ = make_mouse_mode()
    t = 1000.0
    for _ in range(int(fps)):
        mode.handle_input(deflection, 0, False, t)
        t += 1.0 / fps
    return total_movement()


def test_distance_does_not_depend_on_frame_rate():
    fast = run_one_second(952, 110)   # USB
    slow = run_one_second(952, 30)    # Bluetooth
    assert abs(fast - slow) / fast < 0.15, f"110fps={fast}px vs 30fps={slow}px"


def test_long_gap_does_not_teleport_the_cursor():
    """A Bluetooth stall does not make one frame move the whole gap's worth."""
    mode, ctrl = make_mouse_mode()
    mode.handle_input(952, 0, False, 1000.0)   # first frame: no previous time
    MOVES.clear()
    mode.handle_input(952, 0, False, 1002.0)   # 2 second stall
    cfg = ctrl.config["mouse"]
    expected_max = 952 * cfg["base_speed"] * cfg["max_speed_mult"] * (MouseMode.MAX_FRAME_GAP + 0.002)
    assert total_movement() <= expected_max, (
        f"{total_movement()}px moved in one clamped frame, expected <= {expected_max}px")


def test_config_matches_controller_fallback():
    import json
    with open("config.json", "r") as f:
        cfg = json.load(f)["mouse"]
    ctrl = JoystickController(FakeSerial()).config["mouse"]
    assert cfg["base_speed"] == ctrl["base_speed"], (
        f"config.json has base_speed={cfg['base_speed']} but the fallback has "
        f"{ctrl['base_speed']} - keep them identical")


if __name__ == "__main__":
    failures = 0
    for name, fn in sorted(globals().items()):
        if name.startswith("test_") and callable(fn):
            try:
                fn()
                print(f"PASS  {name}")
            except AssertionError as e:
                failures += 1
                print(f"FAIL  {name}: {e}")
    print("\nFAILED" if failures else "\nALL TESTS PASSED")
    sys.exit(1 if failures else 0)

# Wireless Bluetooth Joystick Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make the ESP32 joystick link to the PC over Bluetooth Classic (SPP) while keeping every piece of the existing PC application — dashboard, profiles, config, beeps — working unchanged, with the USB cable still available and taking precedence when present.

**Architecture:** The firmware streams the same ASCII frames over both USB and Bluetooth SPP and accepts commands from both, so it never needs to know which link the PC chose. On Windows an SPP device appears as a plain COM port, so `pyserial` serves either link through one code path. A new PC-side transport module owns link discovery ("probe candidates, accept only a port that actually delivers valid frames"), which is what implements "cable wins": a power bank makes the CP210x enumerate but sends nothing, so the probe falls through to Bluetooth. The pointer speed model becomes time-based (pixels/second rather than pixels/frame) so the feel does not depend on the frame rate.

**Tech Stack:** PlatformIO / Arduino-ESP32 (`esp32dev`), `BluetoothSerial` (SPP, shipped with the core), Python 3.11, pyserial, Flask-SocketIO/gevent, pyautogui.

**Spec:** `docs/superpowers/specs/2026-11-13-bluetooth-wireless-joystick-design.md`

## Global Constraints

- Wire format is unchanged on both links: `rawX,rawY,button\n` out, `BEEP:<n>\n` in, ASCII. No protocol version field, no change to the parser.
- `config.json` and the fallback dict in `controller.py` must always contain identical values — a test enforces this (Task 3).
- No new Python dependencies.
- Bluetooth Classic (SPP) only; the firmware does not use WiFi.
- Device name: `JoystickMouse`. Pairing auto-accepts any host.
- Tests are plain-assert scripts run from the repo root with the project venv: `.\pc_side_py\venv\Scripts\python.exe test\<file>.py`.
- `test/test_rx_framing.py` must keep passing unchanged.
- The engine is always launched from inside `pc_side_py/` (relative `config.json`).

## Review Focus

Inputs and conditions the spec implies but no unit test exercises directly; the owning task's tests pin them:

1. **A COM port that enumerates but carries no data** (power bank in the board's USB socket) — must be rejected after the probe timeout, never accepted as "the link". Task 2.
2. **A partial frame arriving split across reads** — Bluetooth delivers fragments; the reader must reassemble, never mangle. Covered by `test/test_rx_framing.py` (link-agnostic) plus the backlog rule.
3. **A long frame gap** (Bluetooth stall) — must not teleport the cursor; `dt` is clamped. Task 3.
4. **The active link dying mid-session** (cable unplugged) — the engine must drop the controller and rediscover instead of crashing or freezing. Task 2 (open-failure handling) and Task 4 (reconnect behaviour).
5. **A stale `config.json` carrying the old per-frame `base_speed`** — would make the pointer ~110× too fast. Mitigated by the migration and the config/fallback consistency test. Task 3.

---

### Task 1: Firmware dual-link transport

**Files:**
- Modify: `src/main.cpp`
- Modify (only if the build fails): `platformio.ini`

**Interfaces:**
- Consumes: the Arduino-ESP32 core's bundled `BluetoothSerial` library.
- Produces:
  - `void send_frame(int rawX, int rawY, int swValue)` — writes one `"%d,%d,%d\n"` frame to USB and, when a Bluetooth client is connected, to SPP.
  - `void pump_commands(Stream &stream, String &line)` — non-blocking line assembly; feeds complete lines to `handle_beep_command(const String &command)`.
  - `void handle_beep_command(const String &command)` — unchanged beep behaviour for `BEEP:<n>`.
  - `constexpr const char* BT_DEVICE_NAME = "JoystickMouse"`.

There is no host-side unit test for firmware; verification is the build, plus the manual smoke test below.

- [ ] **Step 1: Add Bluetooth to `src/main.cpp`**

Keep the existing pin constants, `setup()` body and the 8 ms loop timing. Add:
- `#include <BluetoothSerial.h>` and `BluetoothSerial SerialBT;`
- In `setup()`, after `Serial.begin(115200)`: `SerialBT.begin(BT_DEVICE_NAME);` (ignore the return value, but do not assume success — guard all writes).
- Replace the four `Serial.print`/`println` calls with `send_frame(rawX, rawY, swValue)`, which does `snprintf(buf, sizeof buf, "%d,%d,%d\n", ...)` then `Serial.print(buf)` and `if (SerialBT.hasClient()) SerialBT.write((uint8_t*)buf, strlen(buf));`
- Replace the blocking `readStringUntil('\n')` block with `pump_commands(Serial, usbLine)` and `pump_commands(SerialBT, btLine)`, where the helper reads byte-by-byte into a 64-char buffer and dispatches complete lines to `handle_beep_command()`. This removes the existing hazard where a command without a newline would freeze the firmware.

- [ ] **Step 2: Build it**

Run: `pio run -e esp32dev`
Expected: `=============================== [SUCCESS]` with `BluetoothSerial` linked.

- [ ] **Step 3: If the build fails on the Bluetooth library**

Set `platform = espressif32@6.5.0` in `platformio.ini` (mature Bluedroid/SPP support) and re-run Step 2. Expected: `[SUCCESS]`. Record the pinned version in the commit message.

- [ ] **Step 4: Manual smoke test**

Run the board from a power bank, pair `JoystickMouse` in Windows (Bluetooth settings → add device), open its outgoing COM port at 115200 in any terminal. Expected: continuous `<int>,<int>,<int>` lines. Unpair/disconnect: the stream stops, and reconnecting restarts it.

- [ ] **Step 5: Commit**

```bash
git add src/main.cpp platformio.ini
git commit -m "feat(firmware): stream joystick frames over Bluetooth SPP alongside USB"
```

---

### Task 2: Transport discovery (PC)

**Files:**
- Create: `pc_side_py/transport.py`
- Test: Create: `test/test_transport.py`

**Interfaces:**
- Consumes: `serial`, `serial.tools.list_ports.comports`.
- Produces:
  ```python
  USB = "usb"; BLUETOOTH = "bluetooth"
  FRAME_RE = re.compile(r"^\d{1,4},\d{1,4},\d$")
  MAX_ADC = 4095
  PROBE_TIMEOUT = 1.2  # seconds a silent candidate may hold before it is rejected

  @dataclass
  class Link:
      port: str
      serial: serial.Serial
      kind: str          # USB | BLUETOOTH

  def classify(description: str, hwid: str) -> str
  def discover_link(preferred: str | None = None,
                    timeout: float = PROBE_TIMEOUT,
                    list_ports=comports,
                    open_serial=serial.Serial) -> Link | None
  ```

`discover_link` builds candidates — `preferred` first, then the remaining ports ordered USB-before-Bluetooth — and returns the first one that yields a valid frame within `timeout`; it closes and drops rejected ports, and returns `None` when nothing answers.

- [ ] **Step 1: Write the failing tests in `test/test_transport.py`**

Stub pyautogui as `test_rx_framing.py` already does, chdir into `pc_side_py`, import from `transport`. The fake port objects must have the same shape `serial.tools.list_ports.comports()` returns (`.device`, `.description`, `.hwid`), and `fake_open` must accept pyserial's `(port, baudrate=, timeout=)` call:

```python
import types

def make_port(device, desc, hwid):
    return types.SimpleNamespace(device=device, description=desc, hwid=hwid)

USB_PORT = make_port("COM10", "Silicon Labs CP210x USB to UART Bridge (COM10)",
                     "USB VID:PID=10C4:EA60")
BT_PORT = make_port("COM14", "Standard Serial over Bluetooth link (COM14)",
                    "BTHENUM\\{00001101-0000-1000-8000-00805F9B34FB}")

class FakeSerial:
    def __init__(self, data=b"", error=None):
        self.buf = bytearray(data); self.error = error; self.closed = False
    @property
    def in_waiting(self): return len(self.buf)
    def read(self, n=1):
        if self.error: raise self.error
        chunk = bytes(self.buf[:n]); del self.buf[:n]; return chunk
    def close(self): self.closed = True

def fake_open(plan):
    def _open(port, baudrate=None, timeout=None):
        item = plan[port]
        if isinstance(item, Exception): raise item
        return FakeSerial(item)
    return _open

def test_classify_usb():
    assert classify(USB_PORT.description, USB_PORT.hwid) == USB

def test_classify_bluetooth():
    assert classify(BT_PORT.description, BT_PORT.hwid) == BLUETOOTH

def test_preferred_port_wins_when_it_streams():
    link = discover_link("COM10", timeout=0.05, list_ports=lambda: [USB_PORT],
                         open_serial=fake_open({"COM10": b"2000,1968,1\r\n"}))
    assert link.port == "COM10" and link.kind == USB

def test_silent_enumerated_port_is_rejected_and_falls_through_to_bluetooth():
    # the power bank: the port exists and opens, but never sends a byte
    link = discover_link(None, timeout=0.05, list_ports=lambda: [USB_PORT, BT_PORT],
                         open_serial=fake_open({"COM10": b"", "COM14": b"2000,1968,1\r\n"}))
    assert link.port == "COM14" and link.kind == BLUETOOTH

def test_open_failure_skips_port():
    link = discover_link(None, timeout=0.05, list_ports=lambda: [USB_PORT, BT_PORT],
                         open_serial=fake_open({"COM10": PermissionError(13, "Access denied"),
                                                "COM14": b"2000,1968,1\r\n"}))
    assert link.port == "COM14"

def test_garbage_does_not_accept_a_port():
    junk = (b"ets Jul 29 2019 12:21:46\r\n"
            b"load:0x3fff0030,len:1184\r\nmode:DIO, clock div:2\r\n")
    assert discover_link(None, timeout=0.05, list_ports=lambda: [USB_PORT],
                         open_serial=fake_open({"COM10": junk})) is None

def test_nothing_answers_returns_none():
    assert discover_link(None, timeout=0.05, list_ports=lambda: [],
                         open_serial=fake_open({})) is None
```

- [ ] **Step 2: Run the tests to verify they fail**

Run: `.\pc_side_py\venv\Scripts\python.exe test\test_transport.py`
Expected: FAIL — `ModuleNotFoundError: No module named 'transport'`

- [ ] **Step 3: Implement `transport.py`**

- `classify`: BLUETOOTH when `"bluetooth"` (case-insensitive) appears in the description or `"BTHENUM"` in the hwid; otherwise USB.
- Candidate order: `preferred` first (whatever its classification), then the rest sorted USB before Bluetooth.
- Probe a candidate: open it with `timeout=0.01`, read whatever arrives for up to `timeout` seconds, split the accumulated bytes on `\n`, and accept the port on the first line matching `FRAME_RE` whose three fields parse as ints within `0..MAX_ADC`. Anything else (boot chatter, `load:...,len:...`) keeps the probe running until the timeout expires.
- Always `close()` a rejected port before trying the next one.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `.\pc_side_py\venv\Scripts\python.exe test\test_transport.py`
Expected: ALL TESTS PASSED

- [ ] **Step 5: Commit**

```bash
git add pc_side_py/transport.py test/test_transport.py
git commit -m "feat(pc): probe and select the active joystick link"
```

---

### Task 3: Time-based pointer speed

**Files:**
- Modify: `pc_side_py/modes.py` (`MouseMode`)
- Modify: `pc_side_py/controller.py` (fallback dict only)
- Modify: `pc_side_py/config.json` (`mouse.base_speed`)
- Modify: `pc_side_py/templates/index.html` (base-speed slider range)
- Test: Create: `test/test_speed_model.py`

**Interfaces:**
- Consumes: the existing `MouseMode.handle_input(dx, dy, sniper_active, current_time)` signature (unchanged).
- Produces:
  - `MouseMode.MAX_FRAME_GAP = 0.05` and instance attribute `self.last_frame_time = 0.0`.
  - `mouse.base_speed` now means **pixels per raw unit per second** (was per frame). Migrated default: `1.65` (= the old `0.015` × ~110 frames/s).
  - Slider `#mouse-base_speed` range `min="0.1" max="5" step="0.05"`.

- [ ] **Step 1: Write the failing tests in `test/test_speed_model.py`**

```python
def test_distance_does_not_depend_on_frame_rate():
    # same deflection, two different frame rates, one second each
    far = run_one_second(deflection=952, fps=110)   # helper: feed frames through MouseMode
    slow = run_one_second(deflection=952, fps=30)
    assert abs(far - slow) / far < 0.15, f"{far} vs {slow}"

def test_long_gap_does_not_teleport_the_cursor():
    moves = feed_frames([(t=0.0, raw_x=3000), (t=2.0, raw_x=3000)])  # a 2 s Bluetooth stall
    ctrl = the_controller_from_feed()
    expected_max = 952 * ctrl.config["mouse"]["base_speed"] * (MAX_FRAME_GAP + 0.002)
    assert sum(abs(m[0]) + abs(m[1]) for m in moves) <= expected_max

def test_config_matches_controller_fallback():
    cfg = json.load(open("pc_side_py/config.json"))["mouse"]
    ctrl = JoystickController(FakeSerial()).config["mouse"]
    assert cfg["base_speed"] == ctrl["base_speed"]
```

`run_one_second` feeds `deflection` worth of frames at the given fps through a real `MouseMode` with a stubbed `pyautogui.moveRel` recording every call; `feed_frames` feeds `(timestamp, raw_x)` pairs on a monotonic clock. Both helpers are test-local.

- [ ] **Step 2: Run the tests to verify they fail**

Run: `.\pc_side_py\venv\Scripts\python.exe test\test_speed_model.py`
Expected: FAIL — `test_distance_does_not_depend_on_frame_rate` shows the 30 fps run travelling ~3.7× further than the 110 fps run.

- [ ] **Step 3: Implement the time-based model in `modes.py`**

In `MouseMode.__init__`: `self.last_frame_time = 0.0`.
At the top of `handle_input`, compute
```python
dt = current_time - self.last_frame_time if self.last_frame_time else 0.0
dt = min(dt, self.MAX_FRAME_GAP)
self.last_frame_time = current_time
```
and multiply the final move by it: `move_x = dy * current_modifier * dt`, `move_y = dx * current_modifier * dt`. Leave the ramp, sniper multiplier and deadzone logic untouched.

- [ ] **Step 4: Migrate the config**

In `pc_side_py/config.json`: `"base_speed": 1.65`.
In `controller.py`'s fallback dict: `"base_speed": 1.65` (and make every other value in that dict identical to the file — they are today).
In `index.html`: the base-speed slider becomes `min="0.1" max="5" step="0.05"` with display text `1.65` (the text is overwritten by `sync_config` anyway).

- [ ] **Step 5: Run the tests to verify they pass**

Run: `.\pc_side_py\venv\Scripts\python.exe test\test_speed_model.py`
Expected: ALL TESTS PASSED

- [ ] **Step 6: Re-run the existing suite**

Run: `.\pc_side_py\venv\Scripts\python.exe test\test_rx_framing.py`
Expected: ALL TESTS PASSED

- [ ] **Step 7: Commit**

```bash
git add pc_side_py/modes.py pc_side_py/controller.py pc_side_py/config.json \
        pc_side_py/templates/index.html test/test_speed_model.py
git commit -m "fix(pc): make pointer speed time-based so it matches on USB and Bluetooth"
```

---

### Task 4: App integration and link status

**Files:**
- Modify: `pc_side_py/app.py`
- Modify: `pc_side_py/templates/index.html`

**Interfaces:**
- Consumes: `transport.discover_link`, `transport.Link` (Task 2).
- Produces: a new Socket.IO event `link_status` with payload `{"kind": "usb"|"bluetooth"|null, "port": str|null}`, emitted whenever the active link changes and again on every browser `connect`. The dashboard renders it in `#link-status` as `searching…`, `USB (COM10)` or `Bluetooth (COM14)`.

`controller.py` is not modified: its `update()` raises out of `self.esp32.in_waiting` on a dead port, which is exactly the signal this task uses.

- [ ] **Step 1: Replace the fail-fast startup in `__main__`**

Delete the try/open/`os._exit(1)` block. Instead: call `discover_link(SERIAL_PORT)`; if it returns a link, build `JoystickController(link.serial)`; if it returns `None`, print `No joystick found yet - searching...` and continue with `joystick_controller = None`. In both cases spawn `background_joystick_loop` and start the dashboard on `127.0.0.1:5000`.

- [ ] **Step 2: Make the background loop own reconnecting**

In `background_joystick_loop`:
```python
while True:
    try:
        if joystick_controller is None:
            link = discover_link(SERIAL_PORT)
            if link is None:
                gevent.sleep(1.0)
                continue
            active_link = link
            joystick_controller = JoystickController(link.serial)
            socketio.emit('link_status', {'kind': link.kind, 'port': link.port})
        else:
            joystick_controller.update()
            now = time.time()
            if now - last_emit >= TELEMETRY_INTERVAL:
                last_emit = now
                ... existing throttled telemetry emit ...
    except Exception:
        # the link died (cable unplugged / device powered off): drop and rediscover
        try:
            joystick_controller.esp32.close()
        except Exception:
            pass
        joystick_controller = None
        active_link = None
        socketio.emit('link_status', {'kind': None, 'port': None})
    gevent.sleep(0.001)
```

- [ ] **Step 3: Report the link to newly opened browsers**

In the `handle_connect` handler, after emitting `sync_config`, add:
`socketio.emit('link_status', {'kind': active_link.kind if active_link else None, 'port': active_link.port if active_link else None})`

- [ ] **Step 4: Add the status element to the dashboard**

In `index.html`, next to `<span id="current-mode">`, add
`<span id="link-status" class="status-badge">searching…</span>`
and in the script:
```js
socket.on('link_status', function (data) {
    const label = !data.kind ? 'searching…'
               : (data.kind === 'bluetooth' ? 'Bluetooth' : 'USB') + ' (' + data.port + ')';
    document.getElementById('link-status').innerText = label;
});
```

- [ ] **Step 5: Compile-check and run the suite**

Run: `.\pc_side_py\venv\Scripts\python.exe -m py_compile pc_side_py\app.py pc_side_py\transport.py`
Expected: no output (success)
Run: `.\pc_side_py\venv\Scripts\python.exe test\test_transport.py` and `... test\test_speed_model.py` and `... test\test_rx_framing.py`
Expected: ALL TESTS PASSED

- [ ] **Step 6: Manual wait-mode smoke test (no hardware needed)**

With nothing on COM10, start the engine: `cd pc_side_py; .\venv\Scripts\python.exe app.py`
Expected: the console prints the searching line, the dashboard loads at `127.0.0.1:5000`, and the status shows `searching…` (no crash, no exit).
Stop the process afterwards.

- [ ] **Step 7: Commit**

```bash
git add pc_side_py/app.py pc_side_py/templates/index.html
git commit -m "feat(pc): auto-discover the link, wait for the device, show it in the dashboard"
```

---

### Task 5: Documentation and hardware checklist

**Files:**
- Modify: `README.md`
- Modify: `TECHNICAL.md`
- Modify: `AGENTS.md`

- [ ] **Step 1: Document wireless setup in `README.md`**

Add a "Wireless (Bluetooth)" section under Quick start: pair `JoystickMouse` once in Windows → add device; the engine probes and connects automatically; the cable still works and takes precedence; a power bank in the board's USB socket looks like a COM port but sends nothing, so Bluetooth is used. Note that pairing auto-accepts any host and that the dashboard must stay open.

- [ ] **Step 2: Document the transport in `TECHNICAL.md`**

Add a section describing: `transport.classify` / `discover_link`, the probe-and-reject rule, the candidate order, the `link_status` event, and the reconnect behaviour. Update §7.1 so `base_speed` is described as px/s per raw unit, and record that the reader/frame rules are link-agnostic.

- [ ] **Step 3: Record the quirks in `AGENTS.md`**

One bullet each: the ESP32 cannot sense the cable (so "cable wins" lives in `transport.py`); a power bank still enumerates a COM port; pairing auto-accepts; the firmware must not use WiFi while `BluetoothSerial` is active; `platformio.ini` may need a pinned `espressif32` version if SPP stops linking.

- [ ] **Step 4: Run the full test suite and commit**

Run: `.\pc_side_py\venv\Scripts\python.exe test\test_rx_framing.py`; `... test\test_transport.py`; `... test\test_speed_model.py`
Expected: ALL TESTS PASSED

```bash
git add README.md TECHNICAL.md AGENTS.md
git commit -m "docs: document the Bluetooth link, probe rules and time-based speed"
```

- [ ] **Step 5: Hand over the hardware checklist (manual, by the user)**

Recorded in the design doc's checklist: flash, pair, confirm live telemetry over Bluetooth with the power bank attached, plug the data cable (expect the dashboard to switch to USB), unplug it (expect Bluetooth to resume with no restart), and power-cycle the device (expect auto-reconnect).

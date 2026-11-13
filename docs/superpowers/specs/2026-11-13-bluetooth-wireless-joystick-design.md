# Design: Wireless (Bluetooth) ESP32 Joystick

Date: 2026-11-13
Branch: `deepanshu/bluetoothWirelessv1.0`
Status: approved (2026-11-13)

## Decided during design

| Decision | Choice |
|---|---|
| Transport | Bluetooth Classic / SPP (appears as a COM port on Windows) |
| App keeps running | Yes — this feature changes the transport only |
| USB fallback | Yes, and the cable wins |
| "Cable wins" enforcement | PC side, via link probing (the ESP32 cannot sense the cable) |
| Build base risk | Verified by compiling the Bluetooth firmware first (`pio run`); if SPP does not link with the current unpinned core, pin `espressif32@6.x`. Builder's call. |
| Pairing | Auto-accept any pairing request, no PIN |
| Startup with no device | Start anyway, show "searching…", connect automatically |
| Frame rate over Bluetooth | Accept whatever rate arrives; interpolation is a known follow-up (see TODOs) |

## Intent and the why

Today the joystick needs a USB cable between the ESP32 and the PC. The cable is
the only thing keeping the device usable at the desk, and it forces the ESP32 to
sit next to the computer. The goal is to make the link wireless so the joystick
can be held anywhere in the room, while **the PC-side application keeps
running** — the Flask/Socket.IO dashboard, the four input profiles, the tuning
sliders, the config file and the buzzer feedback all stay exactly as they are.

Success looks like: power the ESP32 from a power bank, pair it once with the PC,
and the dashboard shows live telemetry and the pointer responds, with no cable
in the way. Plugging a data cable back in still works, and the cable takes
precedence.

## Goals

- The joystick works over Bluetooth with **no PC-side code changes at the
  application layer**: the same engine, dashboard, modes and config.
- The USB cable path keeps working unchanged, and it **wins** when both are
  available.
- The pointer behaves identically over USB and over Bluetooth — same speed,
  same responsiveness for the same stick movement.
- Bluetooth link loss or unplugging the cable recovers automatically; the PC
  engine reconnects without a restart.
- Everything that can be verified without hardware is covered by automated
  tests.

## Non-goals

- **Not a Bluetooth HID mouse.** The PC keeps running this application; we are
  not making the device appear as a generic HID mouse to the OS.
- **Not WiFi.** Bluetooth only, for this iteration.
- No mobile app, no multi-device support, no OTA firmware update.
- No change to the four input profiles, the deadzone/ramp model semantics, or
  the dashboard's layout.

## Constraints

- **The ESP32 is a classic `esp32dev` (ESP32, not S2/S3/C3).** It has Bluetooth
  Classic (SPP) and BLE. We use **Bluetooth Classic / SPP**, because on Windows
  an SPP device appears as a plain COM port — so `pyserial.Serial(port)` works
  for USB and Bluetooth through one code path, with no new Python dependency.
  BLE would need a custom GATT service and a new client library, with
  noticeably worse latency on this chip.
- **The board's USB connector feeds a CP210x USB-UART bridge.** The ESP32 sits
  behind it and cannot tell whether that cable is plugged into a PC or into a
  power bank; it also cannot read DTR/RTS. Therefore **"turn Bluetooth off when
  a cable is plugged in" cannot be implemented on the device**. It is enforced
  on the PC instead, with the same user-visible result (see *Link selection*).
- The ESP32 will be powered from a power bank (USB) or a battery, with the
  joystick module still wired to the ESP32.
- Arduino-ESP32 core is used (PlatformIO `framework = arduino`). The
  `BluetoothSerial` library ships with the core. Using Bluedroid/SPP means the
  firmware must not also use WiFi — it does not today.
- Frame format on the wire is unchanged: `rawX,rawY,button\n` out,
  `BEEP:<n>\n` in, 115200 baud equivalent, ASCII.

## The parts of the how

### 1. Link selection (PC side) — "cable wins"

The PC is the only party that can tell the links apart, so it owns the policy.

1. Build a candidate list: the configured `SERIAL_PORT` first, then every other
   port reported by `serial.tools.list_ports` (excluding obvious non-serial
   devices).
2. Probe each candidate: open it, read for up to ~1.2 s, and accept it only if
   a **valid frame** (`^\d+,\d+,\d+$` with plausible ADC values) arrives.
   - A real data cable → the USB COM port yields frames → **USB wins**.
   - A power bank → the CP210x still enumerates, so a COM port appears, but no
     data flows → the probe times out → the port is rejected → the next
     candidate (the Bluetooth COM port) is probed.
   - Unplugging the data cable → the port dies → the engine re-scans and
     settles on Bluetooth.
3. The active link is reported to the dashboard (a status line: `USB (COM10)` /
   `Bluetooth (COM14)`), and the port list is refreshed when the active port
   fails.
4. The engine reconnects on its own: a failed read on the active port
   re-enters discovery rather than exiting.

### 2. Firmware (`src/main.cpp`)

- Add `BluetoothSerial SerialBT;` and start it in `setup()` with a stable
  device name (`JoystickMouse`). Pairing auto-accepts (the ESP32 accepts any
  host), so the user pairs once in Windows and is done.
- One `sendFrame()` helper writes each frame to **both** links (USB `Serial`
  and `SerialBT`). The ESP32 is autonomous; it never has to know which link the
  PC picked.
- Commands (`BEEP:<n>`) are read from **both** links — the PC may send a beep
  over whichever link it is using. `SerialBT.available()` is checked alongside
  `Serial.available()`.
- Bluetooth frames are **not** rate-limited separately: the link's own
  back-pressure (`BluetoothSerial.write` blocks when its buffer is full) is the
  limit. The PC-side speed model (below) makes the pointer feel identical
  whatever rate arrives.
- The firmware keeps the USB path exactly as it is today.
- Build verification comes first: `pio run -e esp32dev` must succeed with the
  SPP library linked before any application code changes land.

### 3. Time-based pointer speed (PC side) — required, not optional

Today the movement is `dx × base_speed` **per frame**. The pointer's on-screen
speed therefore scales with the frame rate — which is fine when USB always
delivers ~110 frames/s, and wrong over Bluetooth, where the rate is lower and
jitterier. The same stick movement would travel a different distance depending
on the link.

Change the model to **pixels per second**:

```
dt        = time since the previous handled frame (clamped, e.g. 0 .. 50 ms)
modifier  = base_speed × speed_factor            # now px/s per raw unit
move_x    = dy × modifier × dt
move_y    = dx × modifier × dt
```

- `base_speed` changes meaning from "px per raw unit per frame" to **"px per
  raw unit per second"**. The default is migrated so the feel is unchanged:
  `0.015 × ~110 frames/s ≈ 1.65`.
- `config.json` and the fallback defaults in `controller.py` are migrated
  together; the dashboard slider range for `base_speed` is updated to match the
  new units (`0.1 … 5`, step `0.05`).
- A frame gap (e.g. the link stalled for 2 s) must not teleport the cursor, so
  `dt` is clamped.
- The sniper multiplier and the acceleration ramp are unchanged; the ramp is
  still time-based (it already is).

### 4. What stays on the PC

`controller.py`'s framing rules, the button state machine, the four modes in
`modes.py`, the dashboard, the config file and the beep handling are all
unchanged. Only the transport discovery and the speed model change.

### 5. Startup behaviour

The app starts the dashboard even when no link is available yet: it shows a
"searching…" state in the status line and connects as soon as a candidate port
delivers valid frames. A failing active link re-enters discovery instead of
exiting, so unplugging the cable or power-cycling the ESP32 needs no restart.
This replaces today's "open the configured COM port or `os._exit(1)`".

## Testing

- **Port discovery** (new, pure-Python, no hardware): the candidate ordering,
  the "reject a port that enumerates but sends nothing" rule, and the
  "prefer the configured USB port" rule, against a fake `list_ports` and fake
  serial objects.
- **Speed model** (new): given a fixed stick deflection and a frame rate of
  30 fps vs 110 fps, the distance travelled over one second is equal.
- The existing framing/backlog tests (`test/test_rx_framing.py`) must keep
  passing unchanged.
- The firmware and the real Bluetooth link can only be verified on hardware —
  a manual checklist is included in the design.

## Manual verification checklist (hardware)

1. `pio run -e esp32dev -t upload` with the board powered from a power bank.
2. Pair `JoystickMouse` in Windows' Bluetooth settings; note the incoming COM
   port.
3. Start the PC engine: it probes, finds no data on the USB port (power bank),
   connects over Bluetooth, and the dashboard shows live telemetry.
4. Move the stick: the pointer tracks smoothly; the mode-switch beep works.
5. Plug a data cable into the PC: the engine switches to the USB port; the
   dashboard's status line updates.
6. Unplug the data cable: the engine switches back to Bluetooth without a
   restart.
7. Turn the ESP32 off: the engine reports the link lost and waits; turn it
   back on and it reconnects.

## Known follow-ups (not in this branch)

- **Frame interpolation.** If Bluetooth delivers few enough frames per second
  that the pointer looks stepped, predict intermediate positions between
  received frames. Deliberately deferred until the real Bluetooth rate is
  measured on hardware; the time-based speed model is what makes it optional.
- **Explicit link switch in the dashboard** rather than automatic probing.

## Left to the builder

- Exact wording and placement of the link-status line in the dashboard.
- Whether port discovery also tries the Bluetooth port before the other USB
  ports, or strictly USB-first.
- Whether to expose the discovered port list in the dashboard.

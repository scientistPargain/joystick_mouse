# MUST BE AT THE ABSOLUTE TOP to patch libraries before imports.
# thread=False: the BLE client (bleak) runs asyncio in its own real thread and
# relies on real threading primitives — gevent's cooperative ones never wake
# a real thread and the asyncio loop starves. Everything else stays patched.
from gevent import monkey
monkey.patch_all(thread=False)

import ctypes
import os
import json
import time
import threading
import serial
from flask import Flask, render_template
from flask_socketio import SocketIO
import gevent
from controller import JoystickController

# Windows' default timer granularity is ~15.6 ms, which turns gevent.sleep(0.001)
# into a ~15 ms sleep and drops the sensor loop from ~650 Hz to ~65 Hz: half of
# the frames the device sends are then missed and the pointer moves in visible
# steps. Ask for a 1 ms timer period.
try:
    ctypes.windll.winmm.timeBeginPeriod(1)
except Exception:
    pass

# Serial Port Settings
SERIAL_PORT = 'COM10'
BAUD_RATE = 115200

# Which transport the joystick is linked over — 'usb' wins when the cable works,
# bleak takes over otherwise ("cable wins").
LINK_STATE = {'kind': None, 'label': 'Not connected — is the device powered on?'}
_link_lock = threading.Lock()

def link_snapshot():
    with _link_lock:
        return dict(LINK_STATE)

def link_label():
    with _link_lock:
        return LINK_STATE['label']

def set_link(kind, label):
    with _link_lock:
        changed = LINK_STATE['kind'] != kind
        LINK_STATE.update(kind=kind, label=label)
    if changed:
        print(f"[LINK] {label}")

# The sensor loop runs ~650x/s, but the dashboard only needs 50 Hz to look live.
# Emitting every tick floods the browser and can block the gevent hub, which
# stalls the sensor loop and leaves a backlog of frames to be replayed.
TELEMETRY_INTERVAL = 0.02

app = Flask(__name__)
app.config['SECRET_KEY'] = 'joystick_secret_xyz!'
socketio = SocketIO(app, async_mode='gevent', cors_allowed_origins="*")

joystick_controller = None

def load_config_data():
    if os.path.exists("config.json"):
        with open("config.json", "r") as f:
            return json.load(f)
    return {}

def background_joystick_loop():
    global joystick_controller
    last_emit = 0.0
    last_link = None
    while True:
        if joystick_controller:
            try:
                joystick_controller.update()
                now = time.time()
                link = link_snapshot()
                if link != last_link:
                    last_link = link
                    socketio.emit('link_status', link)
                if now - last_emit >= TELEMETRY_INTERVAL:
                    last_emit = now
                    telemetry = joystick_controller.latest_telemetry
                    socketio.emit('telemetry_data', {
                        # The stick module is mounted rotated: the pot's Y axis drives
                        # the pointer's horizontal axis (see the move_x/move_y mapping in
                        # modes.py). Report the axes the pointer actually uses so the
                        # dashboard matches what the cursor does.
                        'raw_x': telemetry['raw_y'],
                        'raw_y': telemetry['raw_x'],
                        'button': telemetry['button'],
                        'dx': telemetry['dy'],
                        'dy': telemetry['dx'],
                        'current_mode': joystick_controller.mode_names[joystick_controller.current_mode_idx]
                    })
            except Exception:
                pass
        gevent.sleep(0.001)

def link_worker():
    """Keep hunting for the joystick forever: USB first, then BLE.

    Both links stream frames constantly (USB ~125 Hz, BLE ~20 Hz). If the
    device was connected and frames stop for 3 s, the link is dead — drop it
    and start hunting again. Real OS thread (no gevent greenlets): the BLE
    connect blocks for seconds and must not stall the hub.
    """
    while True:
        with _link_lock:
            transport = joystick_controller.esp32
        if transport is not None:
            last = getattr(joystick_controller, 'last_frame_at', 0)
            if last and (time.time() - last) > 3.0:
                print("[LINK] Joystick stopped streaming — dropping the link")
                try:
                    transport.close()
                except Exception:
                    pass
                with _link_lock:
                    joystick_controller.esp32 = None
                set_link(None, 'Not connected — is the device powered on?')
            time.sleep(1.0)
            continue

        transport = None
        kind = None
        try:
            transport = serial.Serial(SERIAL_PORT, BAUD_RATE, timeout=0.001)
            kind, label = 'usb', f'USB ({SERIAL_PORT})'
        except Exception:
            try:
                from ble_transport import BleJoystick
                transport = BleJoystick(timeout=6.0)
                kind, label = 'bluetooth', 'Bluetooth (JoystickMouse)'
            except Exception as e:
                print(f"[LINK] No joystick found ({e})")
                kind, label = None, None
        if transport is not None:
            with _link_lock:
                joystick_controller.esp32 = transport
                joystick_controller.last_frame_at = time.time()
            set_link(kind, label)
            time.sleep(1.0)
        else:
            time.sleep(2.0)

@app.route('/')
def index():
    return render_template('index.html')

@socketio.on('connect')
def handle_connect():
    global joystick_controller
    print("[DASHBOARD] Web Client Connected/Refreshed. Reverting memory to disk baseline...")
    
    if joystick_controller:
        # Re-read config.json from disk to wipe out any unsaved trial variations
        joystick_controller.load_config()

    socketio.emit('sync_config', load_config_data())
    socketio.emit('link_status', link_snapshot())

@socketio.on('update_setting')
def handle_setting_update(data):
    """Updates runtime memory parameters instantly for trial testing, without writing to disk."""
    global joystick_controller
    if not joystick_controller:
        return
        
    section = data.get('section')
    key = data.get('key')
    value = data.get('value')
    
    try:
        if isinstance(joystick_controller.config[section][key], bool):
            value = bool(value)
        elif isinstance(joystick_controller.config[section][key], int):
            value = int(value)
        elif isinstance(joystick_controller.config[section][key], float):
            value = float(value)
            
        # Modify active memory framework only
        joystick_controller.config[section][key] = value
        
        # Broadcast configuration updates out to other open browser contexts
        socketio.emit('sync_config', joystick_controller.config)
    except Exception as e:
        print(f"[ERROR] Failed applying runtime setting update: {e}")

@socketio.on('save_configuration')
def handle_save_configuration():
    """Explicitly commits the current memory state structure directly to config.json."""
    global joystick_controller
    if joystick_controller:
        try:
            joystick_controller.save_config()
            print("[DATABASE] Successfully committed memory matrix parameters directly to config.json")
            socketio.emit('save_confirmed', {'status': 'success'})
        except Exception as e:
            print(f"[CRITICAL] Disk write failure: {e}")

@socketio.on('trigger_recenter')
def handle_recenter():
    global joystick_controller
    if joystick_controller:
        joystick_controller.update_offsets()

@socketio.on('trigger_test_beep')
def handle_test_beep(data):
    global joystick_controller
    if joystick_controller:
        count = int(data.get('count', 1))
        payload = f"BEEP:{count}\n"
        try:
            joystick_controller.esp32.write(payload.encode('utf-8'))
        except Exception:
            pass

if __name__ == '__main__':
    # The dashboard always starts, linked or not — link_worker hunts forever.
    joystick_controller = JoystickController(None)
    gevent.spawn(background_joystick_loop)
    threading.Thread(target=link_worker, daemon=True).start()
    socketio.run(app, host='127.0.0.1', port=5000, debug=False)
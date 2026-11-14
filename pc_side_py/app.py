# MUST BE AT THE ABSOLUTE TOP to patch libraries before imports
from gevent import monkey
monkey.patch_all()

import ctypes
import os
import json
import time
from flask import Flask, render_template
from flask_socketio import SocketIO
import gevent
from controller import JoystickController
from transport import discover_link

# Windows' default timer granularity is ~15.6 ms, which turns gevent.sleep(0.001)
# into a ~15 ms sleep and drops the sensor loop from ~650 Hz to ~65 Hz: half of
# the frames the device sends are then missed and the pointer moves in visible
# steps. Ask for a 1 ms timer period.
try:
    ctypes.windll.winmm.timeBeginPeriod(1)
except Exception:
    pass

# Serial Port Settings
# Preferred port to probe first; discovery falls back to every other port when
# it delivers no valid frames (e.g. a power bank in the USB socket).
SERIAL_PORT = 'COM9'

# The sensor loop runs ~650x/s, but the dashboard only needs 50 Hz to look live.
# Emitting every tick floods the browser and can block the gevent hub, which
# stalls the sensor loop and leaves a backlog of frames to be replayed.
TELEMETRY_INTERVAL = 0.02

app = Flask(__name__)
app.config['SECRET_KEY'] = 'joystick_secret_xyz!'
socketio = SocketIO(app, async_mode='gevent', cors_allowed_origins="*")

joystick_controller = None
active_link = None
last_link_port = None  # last port that delivered valid frames; tried first on rediscovery
_link_failures = 0      # consecutive exceptions from the sensor loop
# A single blip on a Bluetooth port (e.g. a ClearCommError hiccup) must not
# tear down the SPP session: dropping and re-opening the port flaps the link,
# which is what users saw as connect/disconnect many times per second.
MAX_CONSECUTIVE_LINK_FAILURES = 8

def load_config_data():
    if os.path.exists("config.json"):
        with open("config.json", "r") as f:
            return json.load(f)
    return {}

def background_joystick_loop():
    global joystick_controller, active_link, last_link_port, _link_failures
    last_emit = 0.0
    while True:
        if joystick_controller is None:
            link = discover_link(last_link_port or SERIAL_PORT)
            if link is None:
                gevent.sleep(1.0)   # nothing on the bus yet: the probe itself paces this
                continue
            active_link = link
            last_link_port = link.port
            _link_failures = 0
            joystick_controller = JoystickController(link.serial)
            print(f"[ENGINE] Joystick linked over {link.kind} on {link.port}")
            socketio.emit('link_status', {'kind': link.kind, 'port': link.port})
        else:
            try:
                joystick_controller.update()
                _link_failures = 0
            except Exception as e:
                _link_failures += 1
                print(f"[ENGINE] sensor loop error #{_link_failures}: {type(e).__name__}: {e}")
                if _link_failures < MAX_CONSECUTIVE_LINK_FAILURES:
                    gevent.sleep(0.05)
                    continue
                # too many consecutive failures: the link really died
                try:
                    joystick_controller.esp32.close()
                except Exception:
                    pass
                joystick_controller = None
                active_link = None
                _link_failures = 0
                print("[ENGINE] Joystick link lost - searching again...")
                socketio.emit('link_status', {'kind': None, 'port': None})
                gevent.sleep(0.05)
                continue

            now = time.time()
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
        gevent.sleep(0.001)

@app.route('/')
def index():
    return render_template('index.html')

@socketio.on('connect')
def handle_connect():
    global joystick_controller, active_link
    print("[DASHBOARD] Web Client Connected/Refreshed. Reverting memory to disk baseline...")

    if joystick_controller:
        # Re-read config.json from disk to wipe out any unsaved trial variations
        joystick_controller.load_config()

    socketio.emit('sync_config', load_config_data())
    socketio.emit('link_status', {
        'kind': active_link.kind if active_link else None,
        'port': active_link.port if active_link else None
    })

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
    link = discover_link(SERIAL_PORT)
    if link is not None:
        active_link = link
        joystick_controller = JoystickController(link.serial)
        print(f"[ENGINE] Joystick linked over {link.kind} on {link.port}")
    else:
        print("No joystick found yet - searching... (the dashboard is up while it waits)")

    gevent.spawn(background_joystick_loop)
    socketio.run(app, host='127.0.0.1', port=5000, debug=False)
"""BLE transport for the JoystickMouse custom control service.

Runs a bleak GATT client on its own asyncio loop in a daemon thread and
exposes the same `in_waiting` / `read` / `write` surface as `serial.Serial`,
so the controller doesn't know how the device is linked.

Wire protocol is identical to USB: `rawX,rawY,button\n` out, `BEEP:<n>\n` in.
"""

import asyncio
import threading

from bleak import BleakClient, BleakScanner

SERVICE_UUID = "00002a02-0000-1000-8000-00805f9b34fb"
TELEMETRY_UUID = "00002a02-0000-1000-8000-00805f9b34fb"
CONTROL_UUID = "00002a03-0000-1000-8000-00805f9b34fb"


class BleError(RuntimeError):
    pass


class BleJoystick:
    def __init__(self, timeout=8.0):
        self._buf = bytearray()
        self._lock = threading.Lock()
        self._connected = threading.Event()
        self._failed = None
        self._loop = None
        self._client = None

        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()
        if not self._connected.wait(timeout):
            self._fail("timed out scanning for JoystickMouse over BLE")
        if self._failed:
            raise BleError(self._failed)

    def _fail(self, why):
        self._failed = why
        self._connected.set()

    # --- pyserial-compatible surface the controller relies on ---
    @property
    def in_waiting(self):
        with self._lock:
            return len(self._buf)

    def read(self, size=4096):
        with self._lock:
            data = bytes(self._buf[:size])
            del self._buf[:size]
        return data

    def write(self, data):
        if self._loop is None or self._client is None:
            raise BleError("not connected")
        fut = asyncio.run_coroutine_threadsafe(
            self._client.write_gatt_char(CONTROL_UUID, bytes(data), response=False),
            self._loop)
        fut.result(timeout=2.0)

    def close(self):
        """Disconnect the GATT client so reconnecting doesn't pile connections."""
        if self._loop is None or self._client is None:
            return

        async def bye():
            try:
                await self._client.disconnect()
            except Exception:
                pass

        try:
            asyncio.run_coroutine_threadsafe(bye(), self._loop).result(timeout=2.0)
        except Exception:
            pass

    # --- asyncio internals ---
    def _on_notify(self, _, data):
        with self._lock:
            self._buf += data
            if len(self._buf) > 4096:
                del self._buf[:-4096]

    def _run(self):
        async def runner():
            devices = await BleakScanner.discover(service_uuids=[SERVICE_UUID], timeout=2.0)
            if not devices:
                self._fail("JoystickMouse not found over BLE (is it powered and free?)")
                return
            async with BleakClient(devices[0].address, timeout=10.0) as client:
                self._client = client
                await client.start_notify(TELEMETRY_UUID, self._on_notify)
                self._connected.set()
                await asyncio.Event().wait()   # hold the connection for the app's lifetime

        try:
            self._loop = asyncio.new_event_loop()
            asyncio.set_event_loop(self._loop)
            self._loop.run_until_complete(runner())
        except Exception as e:
            self._fail(str(e))

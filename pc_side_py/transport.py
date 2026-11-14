"""Link discovery for the joystick transport.

The device streams the same frames over USB and Bluetooth SPP, and it cannot
tell whether its USB cable goes to a PC or to a power bank - both make the
CP210x enumerate a COM port. So the PC decides which link to use: candidates
are probed in order and only a port that actually delivers a joystick frame
is accepted. That is what makes "the cable wins" work without the device
having to sense anything.
"""
from __future__ import annotations

import re
import time
from dataclasses import dataclass

import serial
from serial.tools.list_ports import comports

USB = "usb"
BLUETOOTH = "bluetooth"

FRAME_RE = re.compile(r"^\d{1,4},\d{1,4},\d$")
MAX_ADC = 4095
BAUD_RATE = 115200

# How long a candidate may hold without delivering a frame before it is
# rejected. Generous enough for the device to be mid-boot, short enough that a
# power bank never looks like a link.
PROBE_TIMEOUT = 1.2


@dataclass
class Link:
    port: str
    serial: serial.Serial
    kind: str  # USB | BLUETOOTH


def classify(description: str, hwid: str) -> str:
    """Bluetooth COM ports name themselves; everything else is treated as USB."""
    if "bluetooth" in description.lower() or "BTHENUM" in hwid.upper():
        return BLUETOOTH
    return USB


def _valid_frame(line: bytes) -> bool:
    text = line.decode("ascii", "ignore").strip()
    if not FRAME_RE.match(text):
        return False
    try:
        values = [int(part) for part in text.split(",")]
    except ValueError:
        return False
    return all(0 <= value <= MAX_ADC for value in values)


def _probe(stream: serial.Serial, deadline: float) -> bool:
    """Read one link until a valid frame arrives, then stop.

    Reading byte by byte and stopping at the first good frame leaves every
    later byte unread in the driver buffer, so the controller that takes over
    finds the stream intact instead of losing a partial frame.
    """
    line = bytearray()
    while time.monotonic() < deadline:
        chunk = stream.read(1)
        if not chunk:
            continue
        line += chunk
        if line.endswith(b"\n"):
            if _valid_frame(line[:-1]):
                return True
            line.clear()
    return False


def discover_link(preferred=None, timeout=PROBE_TIMEOUT,
                  list_ports=comports, open_serial=serial.Serial) -> Link | None:
    """Return the first candidate port that delivers a real frame, else None."""
    ports = list(list_ports())

    candidates = [(preferred, next((p for p in ports if p.device == preferred), None))]
    candidates += sorted(
        ((p.device, p) for p in ports if p.device != preferred),
        key=lambda item: (
            classify(item[1].description, item[1].hwid) == BLUETOOTH,
            item[0],
        ),
    )

    for device, info in candidates:
        if not device:
            continue
        description = info.description if info else ""
        hwid = info.hwid if info else ""
        try:
            stream = open_serial(device, baudrate=BAUD_RATE, timeout=0.001)
        except Exception:
            continue
        try:
            accepted = _probe(stream, time.monotonic() + timeout)
        except Exception:
            accepted = False
        if accepted:
            # keep the handle open for the controller; only rejected ports get closed
            return Link(port=device, serial=stream, kind=classify(description, hwid))
        stream.close()
    return None

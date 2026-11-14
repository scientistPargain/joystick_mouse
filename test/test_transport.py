"""Tests for the link-transport discovery (pc_side_py/transport.py).

Run from the repo root:
    .\\pc_side_py\\venv\\Scripts\\python.exe test\\test_transport.py

The rules under test are what make "cable wins" work without the device
knowing which cable is attached:
  * the configured port is tried first;
  * a port that enumerates but never sends data (a power bank in the board's
    USB socket) is rejected after the probe timeout;
  * only a port that delivers a real joystick frame is accepted.
"""
import os
import sys
import types

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PC_SIDE = os.path.join(REPO, "pc_side_py")
sys.path.insert(0, PC_SIDE)
os.chdir(PC_SIDE)

from transport import BLUETOOTH, USB, classify, discover_link


def make_port(device, desc, hwid):
    """Same shape as the objects serial.tools.list_ports.comports() yields."""
    return types.SimpleNamespace(device=device, description=desc, hwid=hwid)


USB_PORT = make_port("COM10", "Silicon Labs CP210x USB to UART Bridge (COM10)",
                     "USB VID:PID=10C4:EA60")
BT_PORT = make_port("COM14", "Standard Serial over Bluetooth link (COM14)",
                    "BTHENUM\\{00001101-0000-1000-8000-00805F9B34FB}")


class FakeSerial:
    """Stands in for serial.Serial: serves queued bytes, raises where asked."""

    def __init__(self, data=b"", error=None):
        self.buf = bytearray(data)
        self.error = error
        self.closed = False

    @property
    def in_waiting(self):
        return len(self.buf)

    def read(self, size=1):
        if self.error:
            raise self.error
        chunk = bytes(self.buf[:size])
        del self.buf[:size]
        return chunk

    def close(self):
        self.closed = True


def fake_open(plan):
    """plan maps a port name to either bytes to serve or an Exception to raise."""
    def _open(port, baudrate=None, timeout=None):
        item = plan[port]
        if isinstance(item, Exception):
            raise item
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
            b"load:0x3fff0030,len:1184\r\n"
            b"mode:DIO, clock div:2\r\n")
    assert discover_link(None, timeout=0.05, list_ports=lambda: [USB_PORT],
                         open_serial=fake_open({"COM10": junk})) is None


def test_winning_link_keeps_an_open_handle():
    fake = FakeSerial(b"2000,1968,1\r\n")
    link = discover_link("COM10", timeout=0.05, list_ports=lambda: [USB_PORT],
                         open_serial=lambda port, baudrate=None, timeout=None: fake)
    assert link.port == "COM10"
    assert not link.serial.closed, "the controller receives the port open — probe closed it"


def test_rejected_port_is_closed():
    fake = FakeSerial(b"")
    link = discover_link(None, timeout=0.05, list_ports=lambda: [USB_PORT],
                         open_serial=lambda port, baudrate=None, timeout=None: fake)
    assert link is None
    assert fake.closed, "rejected ports must be closed before the next candidate is tried"


def test_nothing_answers_returns_none():
    assert discover_link(None, timeout=0.05, list_ports=lambda: [],
                         open_serial=fake_open({})) is None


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

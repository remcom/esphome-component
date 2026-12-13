"""Integration test: power published before grid_meter setup() still counts as valid.

The host build of tests/components/grid_meter/test-preseeded.host.yaml publishes both power
sensors once at boot, before the meter is set up, and never again. The meter must serve
Modbus requests from those readings (data_timeout is 60 s).

Build:  esphome compile tests/components/grid_meter/test-preseeded.host.yaml
Run:    pytest tests/grid_meter/test_preseeded.py -v
"""

from collections.abc import Iterator
from pathlib import Path
import socket
import struct
import subprocess
import time

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
DEVICE = "grid-meter-preseeded-host"
PROGRAM = (
    REPO_ROOT
    / "tests/components/grid_meter/.esphome/build"
    / DEVICE
    / ".pioenvs"
    / DEVICE
    / "program"
)
PORT = 5023


def read_registers() -> bool:
    """FC03 read of the power registers; False when the server refuses or closes."""
    request = struct.pack(">HHHBBHH", 1, 0, 6, 1, 0x03, 0x0028, 2)
    try:
        with socket.create_connection(("127.0.0.1", PORT), timeout=1.0) as sock:
            sock.sendall(request)
            reply = sock.recv(64)
    except OSError:
        return False
    return len(reply) == 13 and reply[7] == 0x03


@pytest.fixture
def device() -> Iterator[None]:
    if not PROGRAM.exists():
        pytest.skip(f"{PROGRAM} not built (esphome compile test-preseeded.host.yaml)")
    proc = subprocess.Popen(
        [str(PROGRAM)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
    )
    try:
        yield
    finally:
        proc.terminate()
        proc.wait(timeout=5)


def test_serves_power_published_before_setup(device: None) -> None:
    deadline = time.monotonic() + 8.0
    while not read_registers():
        assert time.monotonic() < deadline, (
            "meter refuses service although power was published before setup"
        )
        time.sleep(0.2)

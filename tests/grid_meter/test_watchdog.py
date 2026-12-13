"""Integration test: the stale-data watchdog follows the power sensors only.

The host build of tests/components/grid_meter/test-watchdog.host.yaml publishes power for the
first 5 s while its other sensors keep updating every second. Modbus service must stop
data_timeout (3 s) after the last power reading. The test starts the binary itself; it is
skipped when the binary has not been built.

Build:  esphome compile tests/components/grid_meter/test-watchdog.host.yaml
Run:    pytest tests/grid_meter/test_watchdog.py -v
"""

from collections.abc import Iterator
from pathlib import Path
import socket
import struct
import subprocess
import time

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
DEVICE = "grid-meter-watchdog-host"
PROGRAM = (
    REPO_ROOT
    / "tests/components/grid_meter/.esphome/build"
    / DEVICE
    / ".pioenvs"
    / DEVICE
    / "program"
)
PORT = 5022
# test-watchdog.host.yaml: power publishes stop at 5 s, data_timeout is 3 s
POWER_STOPS_S = 5.0
DATA_TIMEOUT_S = 3.0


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
def device() -> Iterator[float]:
    """Start the host binary; yields its start time (time.monotonic())."""
    if not PROGRAM.exists():
        pytest.skip(f"{PROGRAM} not built (esphome compile test-watchdog.host.yaml)")
    proc = subprocess.Popen(
        [str(PROGRAM)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
    )
    started = time.monotonic()
    try:
        yield started
    finally:
        proc.terminate()
        proc.wait(timeout=5)


def test_watchdog_ignores_non_power_sensors(device: float) -> None:
    """Voltage, current and energy keep updating, yet service stops once power goes quiet."""
    deadline = device + POWER_STOPS_S
    while not read_registers():
        assert time.monotonic() < deadline, (
            "no Modbus service while power was publishing"
        )
        time.sleep(0.2)

    deadline = device + POWER_STOPS_S + DATA_TIMEOUT_S + 5.0
    while read_registers():
        assert time.monotonic() < deadline, (
            "Modbus service continued after the power sensors stopped publishing"
        )
        time.sleep(0.2)
    # Service stopped because of the power feed, not before it went quiet
    assert time.monotonic() - device >= POWER_STOPS_S + DATA_TIMEOUT_S - 1.0

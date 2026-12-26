"""Stale-data watchdog, against the host build of tests/components/grid_meter/test-stale.host.yaml.

Build:  esphome compile tests/components/grid_meter/test-stale.host.yaml
Run:    pytest tests/grid_meter/test_host_build.py --host-builds -v
"""

from collections.abc import Callable
import re
import time

from pymodbus.client import ModbusTcpClient
from pymodbus.exceptions import ModbusException

PORT = 5025
TOTAL_POWER = 0x0028
FREQUENCY = 0x0033


def is_served() -> bool:
    client = ModbusTcpClient("127.0.0.1", port=PORT, timeout=0.3, retries=0)
    try:
        if not client.connect():
            return False
        return not client.read_holding_registers(
            TOTAL_POWER, count=2, device_id=1
        ).isError()
    except (ModbusException, OSError):
        return False  # suspended: connections are refused or closed
    finally:
        client.close()


def test_one_phase_without_power_readings_suspends_service(
    start_host_program: Callable,
) -> None:
    """L2 power stops at 4 s (data_timeout 2 s) and is back at 10 s; everything else goes on."""
    start = time.monotonic()
    program = start_host_program("grid_meter", "grid-meter-stale-host")
    samples = []
    while (elapsed := time.monotonic() - start) < 13:
        samples.append((elapsed, is_served()))
        time.sleep(0.2)

    # Margins for the program's own start-up time.
    assert any(served for elapsed, served in samples if elapsed < 4)
    dead = [served for elapsed, served in samples if 7.5 < elapsed < 9.5]
    assert dead
    assert not any(dead)
    assert samples[-1][1], "service did not resume"

    # Valid, not valid while L2 is dead, valid again
    states = [
        line.rsplit(">> ", 1)[1]
        for line in program.log
        if re.search(r"'Data valid' >>", line)
    ]
    assert states[-3:] == ["ON", "OFF", "ON"]


def test_client_connected_and_frequency(start_host_program: Callable) -> None:
    program = start_host_program("grid_meter", "grid-meter-stale-host")
    deadline = time.monotonic() + 4
    client = ModbusTcpClient("127.0.0.1", port=PORT, timeout=0.3, retries=0)
    while True:
        try:
            if client.connect():
                reply = client.read_holding_registers(FREQUENCY, count=1, device_id=1)
                if not reply.isError() and reply.registers != [500]:
                    break
        except (ModbusException, OSError):
            pass  # suspended until the first power readings
        client.close()
        assert time.monotonic() < deadline, "not served"
        time.sleep(0.1)
    assert reply.registers == [499]
    program.wait_log(r"'Client connected' >> ON")
    start = len(program.log)
    client.close()
    program.wait_log(r"'Client connected' >> OFF", start=start)

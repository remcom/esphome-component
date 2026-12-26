"""Modbus write-back, with a fake inverter on a pseudo-terminal.

Build:  esphome compile tests/components/sunspec/test-modbus.host.yaml
Run:    pytest tests/sunspec/test_host_build.py --host-builds -v
"""

from collections.abc import Callable, Iterator
import os
from pathlib import Path
import select
import time
import tty

from pymodbus.client import ModbusTcpClient
import pytest

PTY_LINK = Path("/tmp/sunspec-inverter-bus")
PORT = 5026
API_PORT = 6067
LIMIT_REGISTER = 3051  # power_limit_register in modbus.yaml
REQUEST_LEN = 8  # write single register, also its reply


class FakeInverter:
    def __init__(self) -> None:
        self.master, self.slave = os.openpty()
        tty.setraw(self.slave)
        PTY_LINK.unlink(missing_ok=True)
        PTY_LINK.symlink_to(os.ttyname(self.slave))

    def expect_write(self, timeout: float, answer: bool = True) -> int:
        """Wait for a power limit write; returns the value written."""
        frame = b""
        deadline = time.monotonic() + timeout
        while len(frame) < REQUEST_LEN:
            remaining = max(0.0, deadline - time.monotonic())
            assert select.select([self.master], [], [], remaining)[0], "no limit write"
            frame += os.read(self.master, REQUEST_LEN - len(frame))
        assert frame[:2] == b"\x01\x06"
        assert int.from_bytes(frame[2:4], "big") == LIMIT_REGISTER
        if answer:
            os.write(self.master, frame)
        return int.from_bytes(frame[4:6], "big")

    def expect_silence(self, duration: float) -> None:
        assert not select.select([self.master], [], [], duration)[0], "unexpected write"

    def close(self) -> None:
        os.close(self.master)
        os.close(self.slave)
        PTY_LINK.unlink(missing_ok=True)


@pytest.fixture
def inverter() -> Iterator[FakeInverter]:
    fake = FakeInverter()
    yield fake
    fake.close()


def connect() -> ModbusTcpClient:
    client = ModbusTcpClient("127.0.0.1", port=PORT)
    deadline = time.monotonic() + 10
    while not client.connect():
        assert time.monotonic() < deadline, "no Modbus TCP server"
        time.sleep(0.2)
    return client


def read(client: ModbusTcpClient, address: int, count: int) -> list[int]:
    reply = client.read_holding_registers(address, count=count, device_id=1)
    assert not reply.isError()
    return reply.registers


def test_failed_revert_is_retried(
    inverter: FakeInverter, start_host_program: Callable
) -> None:
    """The energy manager is gone and the inverter misses the revert: it must not stay limited."""
    program = start_host_program("sunspec", "sunspec-modbus-host")
    client = connect()

    # 50 %, disabled again after 2 s without a new command
    reply = client.write_registers(40155, [5000, 0xFFFF, 2, 0xFFFF, 1], device_id=1)
    assert not reply.isError()
    client.close()
    assert inverter.expect_write(timeout=3) == 5000  # register scale 0.01 %

    assert inverter.expect_write(timeout=5, answer=False) == 10000
    program.wait_log(r"got no response; retrying in 5 s")
    commands = program.count_log(r"Power limit .*enabled:")
    assert inverter.expect_write(timeout=8, answer=False) == 10000
    program.wait_log(r"got no response; retrying in 10 s")
    assert inverter.expect_write(timeout=13) == 10000
    # Acknowledged: done. A retry is not a new limit command for on_power_limit.
    inverter.expect_silence(3)
    assert commands == 2
    assert program.count_log(r"Power limit .*enabled:") == commands


def test_full_power_restored_without_commands(
    inverter: FakeInverter, start_host_program: Callable
) -> None:
    """A limit from before a restart must not stay when the energy manager is gone."""
    program = start_host_program("sunspec", "sunspec-modbus-host")
    assert inverter.expect_write(timeout=10) == 10000  # restore_full_power_after: 5s
    assert program.count_log(r"No limit command since boot") == 1


def test_default_revert_timeout_and_entities(
    inverter: FakeInverter, start_host_program: Callable
) -> None:
    """A manager that never writes WMaxLimPct_RvrtTms gets the configured revert timeout."""
    program = start_host_program("sunspec", "sunspec-modbus-host")
    client = connect()
    program.wait_log(r"'SunSpec clients' >> 1")
    reply = client.write_registers(40155, [4000, *[0xFFFF] * 3, 1], device_id=1)
    assert not reply.isError()
    assert inverter.expect_write(timeout=3) == 4000
    program.wait_log(r"'Power limit' >> 40\.00")
    program.wait_log(r"'Power limited' >> ON")

    assert inverter.expect_write(timeout=5) == 10000
    program.wait_log(r"revert timeout \(3 s\) expired")
    program.wait_log(r"'Power limit' >> 100\.00")
    program.wait_log(r"'Power limited' >> OFF")
    # Full power was restored by the revert; the boot timer must not add another write
    inverter.expect_silence(4)
    client.close()
    program.wait_log(r"'SunSpec clients' >> 0")


def test_reactive_power_and_fault(
    inverter: FakeInverter, start_host_program: Callable, press_button: Callable
) -> None:
    program = start_host_program("sunspec", "sunspec-modbus-host")
    client = connect()
    for sensor in ("apparent_power", "reactive_power", "power_factor"):
        program.wait_log(rf"'{sensor}' >> ", timeout=8)
    time.sleep(0.5)
    va, va_sf, var, var_sf, pf, pf_sf = read(client, 40088, 6)
    assert (va, va_sf) == (2550, 0)
    assert (var, var_sf) == (0x10000 - 500, 0)
    assert (pf, pf_sf) == (0x10000 - 9800, 0x10000 - 2)  # -98.00 %
    assert read(client, 40108, 1) == [4]  # MPPT
    press_button(API_PORT, "Fault")
    assert read(client, 40108, 1) == [7]
    client.close()

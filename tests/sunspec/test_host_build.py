"""Modbus write-back, with a fake inverter on a pseudo-terminal.

Build:  esphome compile tests/components/sunspec/test-modbus.host.yaml
Run:    pytest tests/sunspec/test_host_build.py --host-builds -v
"""

import asyncio
from collections.abc import Callable, Iterator
import os
from pathlib import Path
import select
import time
import tty

from aioesphomeapi import APIClient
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


def set_reported_limit(value: float) -> None:
    async def run() -> None:
        client = APIClient("127.0.0.1", API_PORT, None)
        await client.connect(login=True)
        try:
            entities, _ = await client.list_entities_services()
            key = next(e.key for e in entities if e.name == "Reported limit")
            client.number_command(key, value)
            await asyncio.sleep(0.2)
        finally:
            await client.disconnect()

    asyncio.run(run())


def test_limit_feedback(inverter: FakeInverter, start_host_program: Callable) -> None:
    """The inverter acknowledges a limit but keeps using another one."""
    program = start_host_program("sunspec", "sunspec-modbus-host")
    client = connect()
    set_reported_limit(110)
    # 60 %, no revert
    reply = client.write_registers(40155, [6000, 0xFFFF, 0, 0xFFFF, 1], device_id=1)
    assert not reply.isError()
    assert inverter.expect_write(timeout=3) == 6000
    program.wait_log(r"reports a power limit of 110\.00%, requested: 60\.00%")
    program.wait_log(r"'Limit mismatch' >> ON")
    set_reported_limit(60.4)  # rounded by the inverter
    program.wait_log(r"'Limit mismatch' >> OFF")

    # Full power is 100 or more
    reply = client.write_registers(40159, [0], device_id=1)
    assert not reply.isError()
    assert inverter.expect_write(timeout=3) == 10000
    set_reported_limit(110)
    time.sleep(2.5)
    assert program.count_log(r"'Limit mismatch' >> ON") == 1
    client.close()


def test_strings(inverter: FakeInverter, start_host_program: Callable) -> None:
    """Model 160 follows the controls block; the end model comes after it."""
    program = start_host_program("sunspec", "sunspec-modbus-host")
    client = connect()
    for sensor in ("1_power", "1_energy", "1_temperature", "2_voltage", "2_current"):
        program.wait_log(rf"'string_{sensor}' >> ", timeout=8)
    time.sleep(0.2)
    header = read(client, 40176, 10)
    assert header == [160, 48, 0xFFFE, 0xFFFF, 0, 0, 0, 0, 2, 0xFFFF]
    east = read(client, 40186, 20)
    assert east[0] == 1
    assert b"".join(r.to_bytes(2, "big") for r in east[1:9]) == b"East".ljust(16, b"\0")
    # Current and voltage not known, 1500 W, 100.5 kWh, 35 °C, MPPT
    assert east[9:14] == [0xFFFF, 0xFFFF, 1500, 100500 >> 16, 100500 & 0xFFFF]
    assert east[16:] == [35, 4, 0, 0]
    second = read(client, 40206, 20)
    assert second[0] == 2
    assert second[1:3] == [0x5374, 0x7269]  # "String 2"
    assert second[9:14] == [275, 4000, 1100, 0, 0]
    assert second[16:18] == [0x8000, 4]
    assert read(client, 40226, 2) == [0xFFFF, 0]
    assert client.read_holding_registers(40228, count=1, device_id=1).isError()
    client.close()


def test_reactive_power_and_fault(
    inverter: FakeInverter, start_host_program: Callable, press_button: Callable
) -> None:
    program = start_host_program("sunspec", "sunspec-modbus-host")
    client = connect()
    for sensor in ("ac_power", "apparent_power", "reactive_power", "power_factor"):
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

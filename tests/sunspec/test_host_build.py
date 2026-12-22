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


def test_failed_revert_is_retried(
    inverter: FakeInverter, start_host_program: Callable
) -> None:
    """The energy manager is gone and the inverter misses the revert: it must not stay limited."""
    program = start_host_program("sunspec", "sunspec-modbus-host")
    client = ModbusTcpClient("127.0.0.1", port=PORT)
    deadline = time.monotonic() + 10
    while not client.connect():
        assert time.monotonic() < deadline, "no Modbus TCP server"
        time.sleep(0.2)

    # 50 %, disabled again after 2 s without a new command
    reply = client.write_registers(40155, [5000, 0xFFFF, 2, 0xFFFF, 1], device_id=1)
    assert not reply.isError()
    client.close()
    assert inverter.expect_write(timeout=3) == 50

    assert inverter.expect_write(timeout=5, answer=False) == 100
    program.wait_log(r"got no response; retrying in 5 s")
    commands = program.count_log(r"Power limit .*enabled:")
    assert inverter.expect_write(timeout=8, answer=False) == 100
    program.wait_log(r"got no response; retrying in 10 s")
    assert inverter.expect_write(timeout=13) == 100
    # Acknowledged: done. A retry is not a new limit command for on_power_limit.
    inverter.expect_silence(3)
    assert commands == 2
    assert program.count_log(r"Power limit .*enabled:") == commands

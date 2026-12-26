"""Firmware updates (DFU) against a fake XMOS on the fake I2C bus.

Build:  esphome compile tests/components/respeaker_lite/test-fake-bus.host.yaml
Run:    pytest tests/respeaker_lite/test_host_build.py --host-builds -v
"""

from collections.abc import Callable
from pathlib import Path

import pytest

I2C_PATH = "/tmp/respeaker-lite-i2c"
API_PORT = 6064
FIRMWARE = (
    Path(__file__).parents[1] / "components" / "respeaker_lite" / "dummy_firmware.bin"
)
BUNDLED = (1, 1, 0)
BOOT_TIMEOUT = 8  # the version is read 3 s after the reset

RESID_DFU = 240
CMD_READ = 0x80
CMD_DNLOAD = 1
CMD_GETSTATUS = 3
CMD_SETALTERNATE = 64
CMD_GETVERSION = 88
CMD_REBOOT = 89
STATE_DFU_IDLE = 2


class FakeXmos:
    def __init__(self, version: tuple[int, int, int]) -> None:
        self.version = version
        self.refuse: set[int] = set()  # commands not acknowledged
        self.received = b""
        self._answer = b""

    def handle(self, address: int, written: bytes, read_length: int) -> bytes | None:
        assert address == 0x42
        if read_length:
            return self._answer.ljust(read_length, b"\x00")[:read_length]
        if written[0] != RESID_DFU:
            return b""  # speaker mute
        command = written[1] & ~CMD_READ
        if command in self.refuse:
            return None
        if command == CMD_GETVERSION:
            self._answer = bytes([0, *self.version])
        elif command == CMD_GETSTATUS:
            self._answer = bytes([0, 0, 0, 0, 0, STATE_DFU_IDLE])
        elif command == CMD_DNLOAD:
            self.received += written[5 : 5 + written[3]]
        elif command == CMD_REBOOT:
            self.version = BUNDLED
        else:
            assert command == CMD_SETALTERNATE
        return b""


@pytest.fixture
def boot(start_host_program: Callable, fake_i2c: Callable) -> Callable:
    def start(xmos: FakeXmos) -> object:
        fake_i2c(I2C_PATH, xmos.handle)
        return start_host_program("respeaker_lite", "respeaker-lite-fake-bus-host")

    return start


def test_old_firmware_updated_at_boot(boot: Callable) -> None:
    xmos = FakeXmos((1, 0, 9))
    program = boot(xmos)
    program.wait_log(r"DFU done", timeout=BOOT_TIMEOUT)
    assert xmos.received == FIRMWARE.read_bytes()
    program.wait_log(r"XMOS firmware version: 1\.1\.0")


def test_update_that_never_started_can_be_repeated(
    boot: Callable, press_button: Callable
) -> None:
    """The XMOS still has its firmware then, so the component must not be marked failed."""
    xmos = FakeXmos(BUNDLED)
    program = boot(xmos)
    program.wait_log(r"XMOS firmware version: 1\.1\.0", timeout=BOOT_TIMEOUT)

    xmos.refuse = {CMD_SETALTERNATE}
    press_button(API_PORT, "Flash")
    program.wait_log(r"DFU error 1")
    assert not xmos.received

    xmos.refuse = set()
    press_button(API_PORT, "Flash")
    program.wait_log(r"DFU done")
    assert xmos.received == FIRMWARE.read_bytes()


def test_slow_xmos_is_asked_again(boot: Callable) -> None:
    """One missed answer after the reset must not leave the device without audio."""
    xmos = FakeXmos(BUNDLED)
    xmos.refuse = {CMD_GETVERSION}
    program = boot(xmos)
    program.wait_log(r"Reading the XMOS firmware version failed", timeout=BOOT_TIMEOUT)
    xmos.refuse = set()
    program.wait_log(r"XMOS firmware version: 1\.1\.0", timeout=3)


def test_silent_xmos_fails(boot: Callable) -> None:
    xmos = FakeXmos(BUNDLED)
    xmos.refuse = {CMD_GETVERSION}
    program = boot(xmos)
    program.wait_log(r"No response from the XMOS", timeout=BOOT_TIMEOUT + 5)
    assert program.count_log(r"Reading the XMOS firmware version failed") == 5


def test_failed_update_refuses_to_flash_again(boot: Callable) -> None:
    """on_error flashes again in this config: a failed component has no loop() to run that."""
    xmos = FakeXmos((1, 0, 9))
    xmos.refuse = {CMD_DNLOAD}
    program = boot(xmos)
    program.wait_log(r"DFU error 1", timeout=BOOT_TIMEOUT)
    program.wait_log(r"XMOS not ready, firmware update not started")
    assert program.count_log(r"DFU started") == 1

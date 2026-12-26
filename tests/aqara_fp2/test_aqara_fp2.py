"""Integration tests: the host build talks to a fake radar on a pseudo-terminal.

The host build opens /tmp/aqara-fp2-radar as its UART; each test links that path to a fresh
pseudo-terminal, starts the binary and plays the radar. Entity states are read from the binary's
VERBOSE log.

Build:  esphome compile tests/components/aqara_fp2/test.host.yaml
        esphome compile tests/components/aqara_fp2/test-location-off.host.yaml
        esphome compile tests/components/aqara_fp2/test-sleep.host.yaml
        esphome compile tests/components/aqara_fp2/test-fall.host.yaml
Run:    pytest tests/aqara_fp2/test_aqara_fp2.py \
            --aqara-fp2-build-dir=tests/components/aqara_fp2/.esphome/build -v
"""

import asyncio
from collections.abc import Callable, Iterator
import contextlib
from dataclasses import dataclass
import os
from pathlib import Path
import re
import select
import subprocess
import threading
import time
import tty

from aioesphomeapi import APIClient
import pytest

PTY_LINK = Path("/tmp/aqara-fp2-radar")
# radar_timeout in tests/components/aqara_fp2/test.host.yaml
RADAR_TIMEOUT_S = 3
API_PORT = 6068
RESTART_DETECT_S = 5  # RESTART_DETECT_MS in aqara_fp2.cpp
MODE_RESTART_S = 3  # MODE_RESTART_MS in aqara_fp2.cpp

MODE_ZONES = 3
MODE_FALL = 8
MODE_SLEEP = 9

OP_RESPONSE = 0x01
OP_WRITE = 0x02
OP_ACK = 0x03
OP_READ = 0x04
OP_REPORT = 0x05

TYPE_UINT8 = 0x00
TYPE_UINT16 = 0x01
TYPE_UINT32 = 0x02
TYPE_BOOL = 0x04
TYPE_BINARY = 0x06

ATTR_RADAR_SW_VERSION = 0x0102
ATTR_MOTION_DETECT = 0x0103
ATTR_PRESENCE_DETECT = 0x0104
ATTR_MONITOR_MODE = 0x0105
ATTR_PRESENCE_SENSITIVITY = 0x0111
ATTR_LOCATION_REPORT_ENABLE = 0x0112
ATTR_RESET_PRESENCE = 0x0113
ATTR_ZONE_MAP = 0x0114
ATTR_DETECT_ZONE_MOTION = 0x0115
ATTR_WORK_MODE = 0x0116
ATTR_LOCATION_TRACKING_DATA = 0x0117
ATTR_ANGLE_SENSOR_DATA = 0x0120
ATTR_ZONE_SENSITIVITY = 0x0151
ATTR_ZONE_CLOSE_AWAY = 0x0153
ATTR_ZONE_ACTIVATION_LIST = 0x0202
ATTR_TEMPERATURE = 0x0128
ATTR_THERMO_DATA = 0x0141
ATTR_ZONE_PRESENCE = 0x0142
ATTR_DEVICE_DIRECTION = 0x0143
ATTR_INTERFERENCE_MAP = 0x0110
ATTR_EDGE_MAP = 0x0107
ATTR_FALL_DETECT = 0x0121
ATTR_SLEEP_DATA = 0x0159
ATTR_SLEEP_STATE = 0x0161
ATTR_SLEEP_PRESENCE = 0x0167

TARGET_RECORD_LEN = 14

# Configuration writes for tests/components/aqara_fp2/common.yaml (interference and edge grid, a zone
# and a second one without an area).
ATTR_FIRST = 0x0122  # left/right reverse
EXPECTED_CONFIG = [
    ATTR_FIRST,
    0x0170,  # mounting position
    ATTR_LOCATION_REPORT_ENABLE,
    ATTR_PRESENCE_SENSITIVITY,
    0x0163,  # AI person detection
    ATTR_MONITOR_MODE,
    0x0106,  # closing setting
    ATTR_ZONE_CLOSE_AWAY,
    0x0158,  # people count report
    0x0162,  # people number
    0x0172,  # dwell time
    0x0173,  # walk distance
    0x0138,  # thermo enable
    ATTR_THERMO_DATA,
    0x0157,  # posture
    ATTR_WORK_MODE,
    ATTR_INTERFERENCE_MAP,
    ATTR_EDGE_MAP,
    ATTR_ZONE_MAP,
    0x0151,  # zone 1 sensitivity
    ATTR_ZONE_MAP,
    0x0151,  # zone 2 sensitivity
    ATTR_ZONE_ACTIVATION_LIST,
    0x0153,  # zone 1 close/away enable
    0x0153,  # zone 2 close/away enable
]


def crc16(data: bytes) -> int:
    """CRC16/MODBUS."""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def build_frame(op: int, payload: bytes, seq: int = 0) -> bytes:
    header = bytes([0x55, 0x00, 0x01, seq, op, len(payload) >> 8, len(payload) & 0xFF])
    header += bytes([(~(sum(header) - 1)) & 0xFF])
    crc = crc16(header + payload)
    return header + payload + bytes([crc & 0xFF, crc >> 8])


def attribute(attr: int, data_type: int, value: bytes = b"") -> bytes:
    return attr.to_bytes(2, "big") + bytes([data_type]) + value


@dataclass
class Frame:
    op: int
    payload: bytes

    @property
    def attr(self) -> int:
        return int.from_bytes(self.payload[:2], "big")


class FakeRadar:
    def __init__(self, binary: str) -> None:
        self.master, self.slave = os.openpty()
        tty.setraw(self.slave)
        PTY_LINK.unlink(missing_ok=True)
        PTY_LINK.symlink_to(os.ttyname(self.slave))
        self.rx = bytearray()
        self.log: list[str] = []
        self.log_changed = threading.Condition()
        self.proc = subprocess.Popen(
            [binary],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            errors="replace",
        )
        threading.Thread(target=self._read_log, daemon=True).start()
        try:
            self.wait_log(r"Aqara FP2:", timeout=10)
        except BaseException:
            self.close()
            raise

    def _read_log(self) -> None:
        ansi = re.compile(r"\x1b\[[0-9;]*m")
        for line in self.proc.stdout:
            with self.log_changed:
                self.log.append(ansi.sub("", line.rstrip()))
                self.log_changed.notify_all()

    def close(self) -> None:
        self.proc.terminate()
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
        os.close(self.master)
        os.close(self.slave)
        PTY_LINK.unlink(missing_ok=True)

    def send(self, op: int, payload: bytes) -> None:
        os.write(self.master, build_frame(op, payload))

    def report(self, attr: int, data_type: int, value: bytes = b"") -> None:
        self.send(OP_REPORT, attribute(attr, data_type, value))

    def heartbeat(self, version: int = 5) -> None:
        self.report(ATTR_RADAR_SW_VERSION, TYPE_UINT8, bytes([version]))

    def ack(self, frame: Frame, status: int = 0) -> None:
        self.send(OP_ACK, attribute(frame.attr, TYPE_UINT8, bytes([status])))

    def _parse(self) -> Frame | None:
        start = self.rx.find(b"\x55\x00\x01")
        if start < 0:
            del self.rx[:-2]
            return None
        del self.rx[:start]
        if len(self.rx) < 8:
            return None
        length = int.from_bytes(self.rx[5:7], "big")
        if len(self.rx) < 8 + length + 2:
            return None
        frame = bytes(self.rx[: 8 + length + 2])
        del self.rx[: len(frame)]
        assert frame[7] == (~(sum(frame[:7]) - 1)) & 0xFF, "bad header checksum"
        assert int.from_bytes(frame[-2:], "little") == crc16(frame[:-2]), "bad CRC"
        return Frame(op=frame[4], payload=frame[8:-2])

    def read_frame(self, timeout: float) -> Frame | None:
        deadline = time.monotonic() + timeout
        while (frame := self._parse()) is None:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            if select.select([self.master], [], [], remaining)[0]:
                self.rx += os.read(self.master, 1024)
        return frame

    def expect_frame(self, timeout: float = 2.0) -> Frame:
        frame = self.read_frame(timeout)
        assert frame is not None, "no frame from the ESP"
        return frame

    def expect_silence(self, duration: float) -> None:
        frame = self.read_frame(duration)
        assert frame is None, (
            f"unexpected frame: op {frame.op}, attr 0x{frame.attr:04X}"
        )

    def wait_log(self, pattern: str, timeout: float = 2.0, start: int = 0) -> re.Match:
        """Wait for a log line matching `pattern`, looking from line `start` on."""
        regex = re.compile(pattern)
        deadline = time.monotonic() + timeout
        with self.log_changed:
            while True:
                for line in self.log[start:]:
                    if match := regex.search(line):
                        return match
                remaining = deadline - time.monotonic()
                if remaining <= 0 or self.proc.poll() is not None:
                    pytest.fail(f"log line matching {pattern!r} not found")
                self.log_changed.wait(remaining)

    def configure(self) -> list[Frame]:
        """Send a heartbeat and acknowledge the configuration writes."""
        self.heartbeat()
        frames = []
        while (frame := self.read_frame(1.0)) is not None:
            assert frame.op == OP_WRITE
            frames.append(frame)
            self.ack(frame)
        self.wait_log(r"Radar configured")
        return frames


def _start_radar(request: pytest.FixtureRequest, device: str) -> FakeRadar:
    build_dir = request.config.getoption("--aqara-fp2-build-dir")
    if build_dir is None:
        pytest.skip("--aqara-fp2-build-dir not provided")
    binary = Path(build_dir) / device / ".pioenvs" / device / "program"
    assert binary.is_file(), f"{binary} not built"
    return FakeRadar(str(binary))


@pytest.fixture
def radar(request: pytest.FixtureRequest) -> Iterator[FakeRadar]:
    """test.host.yaml: location reporting on."""
    fake = _start_radar(request, "aqara-fp2-host")
    yield fake
    with contextlib.suppress(OSError):
        fake.close()


@pytest.fixture
def radar_location_off(request: pytest.FixtureRequest) -> Iterator[FakeRadar]:
    """test-location-off.host.yaml: location reporting off at boot."""
    fake = _start_radar(request, "aqara-fp2-location-off-host")
    yield fake
    with contextlib.suppress(OSError):
        fake.close()


@pytest.fixture
def radar_sleep(request: pytest.FixtureRequest) -> Iterator[FakeRadar]:
    """test-sleep.host.yaml"""
    fake = _start_radar(request, "aqara-fp2-sleep-host")
    yield fake
    with contextlib.suppress(OSError):
        fake.close()


@pytest.fixture
def radar_fall(request: pytest.FixtureRequest) -> Iterator[FakeRadar]:
    """test-fall.host.yaml"""
    fake = _start_radar(request, "aqara-fp2-fall-host")
    yield fake
    with contextlib.suppress(OSError):
        fake.close()


def test_nothing_sent_before_heartbeat(radar: FakeRadar) -> None:
    radar.expect_silence(1.0)


def test_configuration_sent_one_write_at_a_time(radar: FakeRadar) -> None:
    radar.heartbeat()
    frames = []
    for _ in EXPECTED_CONFIG:
        frame = radar.expect_frame()
        assert frame.op == OP_WRITE
        # The next write waits for this one's ACK.
        radar.expect_silence(0.2)
        frames.append(frame)
        radar.ack(frame)
    radar.expect_silence(0.5)
    radar.wait_log(r"Radar configured")
    radar.wait_log(r"'Radar version' >> '5'")

    assert [frame.attr for frame in frames] == EXPECTED_CONFIG
    zone_map = next(frame for frame in frames if frame.attr == ATTR_ZONE_MAP)
    # type, 16-bit length (41), zone id 1, then rows 0-2 with input columns 2-4 set (bits 11-9).
    assert zone_map.payload[2:6] == bytes([TYPE_BINARY, 0, 41, 1])
    assert zone_map.payload[6:12] == bytes([0x0E, 0x00] * 3)
    assert not any(zone_map.payload[12:])


def test_reports_acknowledged_and_published(radar: FakeRadar) -> None:
    radar.configure()

    radar.report(ATTR_PRESENCE_DETECT, TYPE_UINT8, b"\x01")
    ack = radar.expect_frame()
    assert (ack.op, ack.attr) == (OP_ACK, ATTR_PRESENCE_DETECT)
    radar.wait_log(r"'Presence' >> ON")

    radar.report(ATTR_ZONE_PRESENCE, TYPE_UINT16, b"\x01\x01")
    assert radar.expect_frame().op == OP_ACK
    radar.wait_log(r"'Sofa presence' >> ON")

    radar.report(ATTR_TEMPERATURE, TYPE_UINT16, (23).to_bytes(2, "big"))
    assert radar.expect_frame().op == OP_ACK
    radar.wait_log(r"'Radar temperature' >> 23")


def test_movement_events_drive_motion(radar: FakeRadar) -> None:
    """Movement events fire the event entity; motion goes on, and off on leave or timeout."""
    radar.configure()

    start = len(radar.log)
    radar.report(ATTR_MOTION_DETECT, TYPE_UINT8, b"\x00")
    assert radar.expect_frame().op == OP_ACK
    radar.wait_log(r"Movement event enter", start=start)
    radar.wait_log(r"'Motion' >> ON", start=start)
    # motion_timeout is 1 s in common.yaml.
    radar.wait_log(r"'Motion' >> OFF", start=start)

    start = len(radar.log)
    radar.report(ATTR_MOTION_DETECT, TYPE_UINT8, b"\x06")
    radar.wait_log(r"Movement event approach", start=start)
    radar.wait_log(r"'Motion' >> ON", start=start)
    radar.report(ATTR_MOTION_DETECT, TYPE_UINT8, b"\x01")
    radar.wait_log(r"Movement event leave", start=start)
    radar.wait_log(r"'Motion' >> OFF", timeout=0.5, start=start)

    start = len(radar.log)
    radar.report(ATTR_MOTION_DETECT, TYPE_UINT8, b"\x03")
    radar.wait_log(r"Unknown movement event 3", start=start)
    assert "Movement event" not in "\n".join(radar.log[start:])


def test_presence_cleared_clears_motion(radar: FakeRadar) -> None:
    radar.configure()

    start = len(radar.log)
    radar.report(ATTR_MOTION_DETECT, TYPE_UINT8, b"\x07")
    radar.wait_log(r"'Motion' >> ON", start=start)
    radar.report(ATTR_PRESENCE_DETECT, TYPE_UINT8, b"\x00")
    radar.wait_log(r"'Motion' >> OFF", timeout=0.5, start=start)


def test_zone_motion_times_out(radar: FakeRadar) -> None:
    radar.configure()

    start = len(radar.log)
    radar.report(ATTR_DETECT_ZONE_MOTION, TYPE_UINT16, b"\x01\x04")
    assert radar.expect_frame().op == OP_ACK
    radar.wait_log(r"'Sofa motion' >> ON", start=start)
    radar.wait_log(r"'Sofa motion' >> OFF", start=start)

    start = len(radar.log)
    radar.report(ATTR_DETECT_ZONE_MOTION, TYPE_UINT16, b"\x01\x01")
    radar.wait_log(r"'Sofa motion' >> ON", start=start)
    radar.report(ATTR_ZONE_PRESENCE, TYPE_UINT16, b"\x01\x00")
    radar.wait_log(r"'Sofa motion' >> OFF", timeout=0.5, start=start)


def test_zone_events(radar: FakeRadar) -> None:
    """Only enter and leave are about the zone itself; near the zone is not motion in it."""
    radar.configure()
    start = len(radar.log)
    for state, event in ((0x10, "approach"), (0x20, "away")):
        radar.report(ATTR_DETECT_ZONE_MOTION, TYPE_UINT16, bytes([1, state]))
        radar.wait_log(rf"Sofa event {event}", start=start)
    assert not any("'Sofa motion' >> ON" in line for line in radar.log[start:])

    radar.report(ATTR_DETECT_ZONE_MOTION, TYPE_UINT16, b"\x01\x01")
    radar.wait_log(r"Sofa event enter", start=start)
    radar.wait_log(r"'Sofa motion' >> ON", start=start)
    radar.report(ATTR_DETECT_ZONE_MOTION, TYPE_UINT16, b"\x01\x02")
    radar.wait_log(r"Sofa event leave", start=start)
    radar.wait_log(r"'Sofa motion' >> OFF", timeout=0.5, start=start)


def test_reset_presence(radar: FakeRadar, press_button: Callable) -> None:
    press_button(API_PORT, "Reset presence")
    radar.wait_log(r"Presence not reset")
    radar.configure()
    press_button(API_PORT, "Reset presence")
    write = radar.expect_frame()
    assert (write.op, write.attr) == (OP_WRITE, ATTR_RESET_PRESENCE)
    assert write.payload[2:] == bytes([TYPE_BOOL, 1])


def test_location_report_publishes_targets(radar: FakeRadar) -> None:
    radar.configure()
    record = bytes([0])
    for value in (100, -200, 1500, -30):  # x, y, z, speed
        record += value.to_bytes(2, "big", signed=True)
    record += bytes([0, 9, 0, 1, 1])  # snr, classification, posture (sitting), zone
    blob = bytes([1]) + record
    radar.report(
        ATTR_LOCATION_TRACKING_DATA, TYPE_BINARY, len(blob).to_bytes(2, "big") + blob
    )

    assert radar.expect_frame().op == OP_ACK
    radar.wait_log(r"'Target 1 X' >> 100 mm")
    radar.wait_log(r"'Target 1 Y' >> -200 mm")
    radar.wait_log(r"'Target 1 speed' >> -30 mm/s")
    radar.wait_log(r"'Target 1 classification' >> 0")
    radar.wait_log(r"'Target 1 posture' >> 'sitting'")
    radar.wait_log(r"'Target count' >> 1")
    radar.wait_log(r"'Has target' >> ON")


def test_configuration_resets_location_entities(radar: FakeRadar) -> None:
    radar.configure()
    radar.wait_log(r"'Target count' >> 0")
    radar.wait_log(r"'Has target' >> OFF")


def test_location_entities_unknown_while_reporting_off(
    radar_location_off: FakeRadar,
) -> None:
    frames = radar_location_off.configure()
    location = next(f for f in frames if f.attr == ATTR_LOCATION_REPORT_ENABLE)
    assert location.payload[3] == 0

    blob = bytes([1]) + bytes(TARGET_RECORD_LEN)
    radar_location_off.report(
        ATTR_LOCATION_TRACKING_DATA, TYPE_BINARY, len(blob).to_bytes(2, "big") + blob
    )
    assert radar_location_off.expect_frame().op == OP_ACK
    radar_location_off.expect_silence(0.3)
    log = "\n".join(radar_location_off.log)
    assert "'Has target' >>" not in log
    assert "'Target count' >>" not in log
    assert "'Target 1 X' >>" not in log


def target_blob(x: int) -> bytes:
    record = bytes([0]) + x.to_bytes(2, "big", signed=True)
    record += bytes(TARGET_RECORD_LEN - len(record))
    blob = bytes([1]) + record
    return len(blob).to_bytes(2, "big") + blob


def test_target_positions_throttled(radar: FakeRadar) -> None:
    """target_update_interval is 1 s: a new target at once, then one position per second."""
    radar.configure()
    for x in range(100, 110):
        radar.report(ATTR_LOCATION_TRACKING_DATA, TYPE_BINARY, target_blob(x))
        time.sleep(0.02)
    radar.wait_log(r"'Target 1 X' >> 100 mm", timeout=0.5)
    # The last position is published although no other report follows.
    radar.wait_log(r"'Target 1 X' >> 109 mm", timeout=1.5)
    positions = [line for line in radar.log if "'Target 1 X' >> 1" in line]
    assert len(positions) == 2


def select_option(name: str, option: str) -> None:
    async def run() -> None:
        client = APIClient("127.0.0.1", API_PORT, None)
        await client.connect(login=True)
        try:
            entities, _ = await client.list_entities_services()
            key = next(entity.key for entity in entities if entity.name == name)
            client.select_command(key, option)
            await asyncio.sleep(0.2)
        finally:
            await client.disconnect()

    asyncio.run(run())


@pytest.fixture
def default_sensitivity(radar: FakeRadar, press_button: Callable) -> Iterator[None]:
    """The selects store their choice, also between test runs."""
    press_button(API_PORT, "Default sensitivity")
    yield
    press_button(API_PORT, "Default sensitivity")


@pytest.mark.usefixtures("default_sensitivity")
def test_sensitivity_changed_at_runtime(radar: FakeRadar) -> None:
    radar.configure()

    select_option("Presence sensitivity", "high")
    write = radar.expect_frame()
    assert (write.op, write.attr) == (OP_WRITE, ATTR_PRESENCE_SENSITIVITY)
    assert write.payload[2:] == bytes([TYPE_UINT8, 3])
    radar.ack(write)

    select_option("Sofa sensitivity", "low")
    write = radar.expect_frame()
    assert (write.op, write.attr) == (OP_WRITE, ATTR_ZONE_SENSITIVITY)
    assert write.payload[2:] == bytes([TYPE_UINT16, 1, 1])

    # Not acknowledged: back to what the radar uses.
    start = len(radar.log)
    radar.wait_log(r"'Sofa sensitivity' >> high", timeout=3, start=start)


@pytest.mark.usefixtures("default_sensitivity")
def test_refused_sensitivity_reverted(radar: FakeRadar) -> None:
    """With AI person detection on, the radar refuses every sensitivity but the highest."""
    radar.configure()
    start = len(radar.log)
    select_option("Presence sensitivity", "low")
    radar.ack(radar.expect_frame(), status=1)
    radar.wait_log(r"Radar refused 0x0111", start=start)
    radar.wait_log(r"'Presence sensitivity' >> medium", start=start)


@pytest.mark.usefixtures("default_sensitivity")
def test_sensitivity_changed_before_configuration(radar: FakeRadar) -> None:
    select_option("Presence sensitivity", "low")
    radar.expect_silence(0.3)
    frames = radar.configure()
    write = next(f for f in frames if f.attr == ATTR_PRESENCE_SENSITIVITY)
    assert write.payload[3] == 1


def set_numbers(**values: int) -> None:
    """Set number entities, given as Name_Corner=value."""

    async def run() -> None:
        client = APIClient("127.0.0.1", API_PORT, None)
        await client.connect(login=True)
        try:
            entities, _ = await client.list_entities_services()
            keys = {entity.name: entity.key for entity in entities}
            for name, value in values.items():
                client.number_command(keys[name.replace("_", " ")], value)
            await asyncio.sleep(0.2)
        finally:
            await client.disconnect()

    asyncio.run(run())


def zone_map(first_row: int, rows: int, columns: int) -> bytes:
    grid = bytes(2 * first_row) + columns.to_bytes(2, "big") * rows
    return grid + bytes(40 - len(grid))


def acknowledge_writes(radar: FakeRadar) -> list[Frame]:
    frames = []
    while (frame := radar.read_frame(1.5)) is not None:
        assert frame.op == OP_WRITE
        frames.append(frame)
        radar.ack(frame)
    return frames


@pytest.fixture
def default_zones(radar: FakeRadar, press_button: Callable) -> Iterator[None]:
    """The zone numbers are stored, also between test runs."""
    press_button(API_PORT, "Default zones")
    yield
    press_button(API_PORT, "Default zones")


@pytest.mark.usefixtures("default_zones")
def test_zone_drawn_at_runtime(radar: FakeRadar) -> None:
    frames = radar.configure()
    activation = next(f for f in frames if f.attr == ATTR_ZONE_ACTIVATION_LIST)
    assert activation.payload[5:8] == bytes([0, 1, 0])  # zone 2 has no area yet
    radar.wait_log(r"'Sofa X1' >> 3")

    # Corners in any order; only the changed zone is sent, once.
    set_numbers(Desk_X1=14, Desk_Y1=6, Desk_X2=13, Desk_Y2=5)
    frames = acknowledge_writes(radar)
    assert [frame.attr for frame in frames] == [
        ATTR_ZONE_MAP,
        ATTR_ZONE_SENSITIVITY,
        ATTR_ZONE_ACTIVATION_LIST,
        ATTR_ZONE_CLOSE_AWAY,
    ]
    # Columns 13 and 14 are the last two bits of the map's rows.
    assert frames[0].payload[5:] == bytes([2]) + zone_map(4, 2, 0x0003)
    assert frames[2].payload[5:8] == bytes([0, 1, 2])
    radar.wait_log(r"'Desk presence' >> OFF")
    radar.report(ATTR_ZONE_PRESENCE, TYPE_UINT16, b"\x02\x01")
    assert radar.expect_frame().op == OP_ACK
    radar.wait_log(r"'Desk presence' >> ON")

    # A corner at 0 removes the zone.
    start = len(radar.log)
    set_numbers(Desk_X1=0)
    frames = acknowledge_writes(radar)
    assert frames[0].payload[5:] == bytes([2]) + bytes(40)
    assert frames[2].payload[5:8] == bytes([0, 1, 0])
    radar.wait_log(r"'Desk presence' >> UNKNOWN", start=start)


@pytest.mark.usefixtures("default_zones")
def test_areas_drawn_at_runtime(radar: FakeRadar) -> None:
    frames = {frame.attr: frame for frame in radar.configure()}
    assert not any(frames[ATTR_INTERFERENCE_MAP].payload[5:])
    assert not any(frames[ATTR_EDGE_MAP].payload[5:])

    set_numbers(Fan_X1=1, Fan_Y1=2, Fan_X2=2, Fan_Y2=2)
    frames = acknowledge_writes(radar)
    assert frames[0].attr == ATTR_INTERFERENCE_MAP
    assert frames[0].payload[5:] == zone_map(1, 1, 0x3000)
    assert ATTR_EDGE_MAP not in [frame.attr for frame in frames]
    assert ATTR_ZONE_MAP not in [frame.attr for frame in frames]

    # The radar wants the cells outside the room
    set_numbers(Room_X1=1, Room_Y1=1, Room_X2=14, Room_Y2=10)
    frames = acknowledge_writes(radar)
    assert frames[0].attr == ATTR_EDGE_MAP
    room = zone_map(0, 10, 0x3FFF)
    assert frames[0].payload[5:] == bytes(cells ^ 0xFF for cells in room)


@pytest.mark.usefixtures("default_zones")
def test_zone_drawn_before_configuration(radar: FakeRadar) -> None:
    set_numbers(Sofa_X1=1, Sofa_X2=1)
    radar.expect_silence(0.3)
    frames = radar.configure()
    assert len(frames) == len(EXPECTED_CONFIG)
    sofa = next(f for f in frames if f.attr == ATTR_ZONE_MAP)
    assert sofa.payload[5:] == bytes([1]) + zone_map(0, 3, 0x2000)


@pytest.mark.usefixtures("default_zones")
def test_unacknowledged_zone_change_sent_again(radar: FakeRadar) -> None:
    radar.configure()
    set_numbers(Sofa_X2=4)
    radar.heartbeat()  # radar_timeout is 3 s; ignored otherwise while configured
    for _ in range(3):
        assert radar.expect_frame().attr == ATTR_ZONE_MAP
    radar.wait_log(r"Radar did not acknowledge 0x0114")
    sofa = next(f for f in radar.configure() if f.attr == ATTR_ZONE_MAP)
    assert sofa.payload[5:] == bytes([1]) + zone_map(0, 3, 0x0C00)


def test_radar_restart_detected(radar: FakeRadar) -> None:
    """The radar asks for its tilt only when it starts: asked again, it lost its configuration."""
    radar.configure()
    radar.send(OP_RESPONSE, ATTR_ANGLE_SENSOR_DATA.to_bytes(2, "big"))
    assert radar.expect_frame().op == OP_READ
    # Right after the configuration started it is the question of the same start.
    assert not any("The radar restarted" in line for line in radar.log)
    for _ in range(RESTART_DETECT_S + 1):
        time.sleep(1)
        radar.heartbeat()
    radar.expect_silence(0.2)

    # It asks for its orientation every 36 s, also without a restart.
    radar.send(OP_RESPONSE, ATTR_DEVICE_DIRECTION.to_bytes(2, "big"))
    assert radar.expect_frame().op == OP_READ
    radar.expect_silence(0.3)
    assert not any("The radar restarted" in line for line in radar.log)

    radar.send(OP_RESPONSE, ATTR_ANGLE_SENSOR_DATA.to_bytes(2, "big"))
    assert radar.expect_frame().op == OP_READ
    radar.wait_log(r"The radar restarted")
    radar.wait_log(r"'Presence' >> UNKNOWN")
    assert len(radar.configure()) == len(EXPECTED_CONFIG)


def switch_mode(radar: FakeRadar, mode: int) -> list[Frame]:
    """The radar starts in zone detection, is switched to `mode`, restarts and is configured."""
    radar.heartbeat()
    radar.report(ATTR_WORK_MODE, TYPE_UINT8, bytes([MODE_ZONES]))
    assert radar.expect_frame().op == OP_ACK
    radar.heartbeat()
    write = radar.expect_frame()
    assert (write.op, write.attr) == (OP_WRITE, ATTR_WORK_MODE)
    assert write.payload[2:] == bytes([TYPE_UINT8, mode])
    radar.ack(write)

    # Not configured before the radar is up again
    radar.heartbeat()
    radar.report(ATTR_WORK_MODE, TYPE_UINT8, bytes([mode]))
    assert radar.expect_frame().op == OP_ACK
    radar.expect_silence(MODE_RESTART_S)
    return radar.configure()


def test_sleep(radar_sleep: FakeRadar) -> None:
    radar = radar_sleep
    frames = switch_mode(radar, MODE_SLEEP)
    assert {frame.attr: frame.payload[2:] for frame in frames} == {
        ATTR_FIRST: bytes([TYPE_UINT8, 0]),
        0x0170: bytes([TYPE_UINT8, 1]),
        ATTR_LOCATION_REPORT_ENABLE: bytes([TYPE_UINT8, 1]),
        0x0178: bytes([TYPE_UINT16, 0, 250]),
        0x0169: bytes([TYPE_UINT32, 0, 160, 0, 200]),
        0x0168: bytes([TYPE_UINT8, 1]),
        0x0177: bytes([TYPE_UINT16, 0, 55]),
    }

    def vitals(heart: int, heart_ok: int, breath: int, breath_ok: int) -> None:
        record = bytes([6, 0, 0, heart, 0, heart_ok, breath, 0, breath_ok, 5, 5, 2])
        radar.report(ATTR_SLEEP_DATA, TYPE_BINARY, b"\x00\x0c" + record)

    radar.report(ATTR_SLEEP_PRESENCE, TYPE_UINT8, b"\x01")
    radar.wait_log(r"'In bed' >> ON")
    radar.report(ATTR_SLEEP_STATE, TYPE_UINT8, b"\x02")
    radar.wait_log(r"'Sleep state' >> 'deep'")
    # The radar's placeholders until it measures something
    vitals(70, 50, 15, 50)
    vitals(61, 100, 13, 100)
    radar.wait_log(r"'Heart rate' >> 61")
    radar.wait_log(r"'Breathing rate' >> 13")
    assert not any("'Heart rate' >> 70" in line for line in radar.log)

    start = len(radar.log)
    radar.report(ATTR_SLEEP_PRESENCE, TYPE_UINT8, b"\x00")
    radar.wait_log(r"'In bed' >> OFF", start=start)
    radar.wait_log(r"'Heart rate' >> (nan|UNKNOWN)", start=start)
    radar.wait_log(r"'Sleep state' >> 'none'", start=start)


def test_fall(radar_fall: FakeRadar) -> None:
    radar = radar_fall
    frames = switch_mode(radar, MODE_FALL)
    writes = {frame.attr: frame.payload[2:] for frame in frames}
    assert writes[0x0123] == bytes([TYPE_UINT8, 3])
    assert writes[0x0178] == (bytes([TYPE_UINT16]) + (260).to_bytes(2, "big"))
    assert ATTR_WORK_MODE not in writes
    radar.wait_log(r"'Fall' >> OFF")
    radar.report(ATTR_FALL_DETECT, TYPE_UINT8, b"\x01")
    radar.wait_log(r"'Fall' >> ON")


def test_mode_not_taken(radar_fall: FakeRadar) -> None:
    """The radar stores its mode in flash: only a few attempts."""
    radar = radar_fall
    for _ in range(3):
        radar.report(ATTR_WORK_MODE, TYPE_UINT8, bytes([MODE_ZONES]))
        assert radar.expect_frame().op == OP_ACK
        radar.heartbeat()
        write = radar.expect_frame()
        assert write.attr == ATTR_WORK_MODE
        radar.ack(write)
        time.sleep(MODE_RESTART_S + 0.2)
    radar.report(ATTR_WORK_MODE, TYPE_UINT8, bytes([MODE_ZONES]))
    assert radar.expect_frame().op == OP_ACK
    radar.heartbeat()
    radar.wait_log(r"does not start in the configured mode")
    radar.expect_silence(0.5)


def test_corrupt_frame_ignored(radar: FakeRadar) -> None:
    frame = bytearray(
        build_frame(OP_REPORT, attribute(ATTR_PRESENCE_DETECT, TYPE_UINT8, b"\x01"))
    )
    frame[-1] ^= 0xFF
    os.write(radar.master, frame)
    radar.expect_silence(0.5)
    radar.wait_log(r"Frame CRC mismatch")


def test_truncated_frame_dropped_after_gap(radar: FakeRadar) -> None:
    """A frame cut short must not swallow the next frame once the line has been quiet."""
    report = build_frame(
        OP_REPORT, attribute(ATTR_PRESENCE_DETECT, TYPE_UINT8, b"\x01")
    )
    os.write(radar.master, report[:5])
    time.sleep(0.2)
    os.write(radar.master, report)
    ack = radar.expect_frame()
    assert (ack.op, ack.attr) == (OP_ACK, ATTR_PRESENCE_DETECT)


def test_oversized_report_acknowledged(radar: FakeRadar) -> None:
    """Reports too long to process (thermal data) are still acknowledged, and decoding goes on."""
    blob = bytes(120)
    radar.report(ATTR_THERMO_DATA, TYPE_BINARY, len(blob).to_bytes(2, "big") + blob)
    ack = radar.expect_frame()
    assert (ack.op, ack.attr) == (OP_ACK, ATTR_THERMO_DATA)
    radar.wait_log(r"Ignoring 0x0141")

    radar.report(ATTR_PRESENCE_DETECT, TYPE_UINT8, b"\x01")
    assert radar.expect_frame().attr == ATTR_PRESENCE_DETECT


@pytest.mark.parametrize(
    ("attr", "value"),
    [
        (ATTR_DEVICE_DIRECTION, attribute(ATTR_DEVICE_DIRECTION, TYPE_UINT8, b"\x00")),
        (
            ATTR_ANGLE_SENSOR_DATA,
            attribute(ATTR_ANGLE_SENSOR_DATA, TYPE_UINT16, b"\x00\x00"),
        ),
    ],
)
def test_radar_query_answered(radar: FakeRadar, attr: int, value: bytes) -> None:
    """Without an accelerometer the answer is "upright" (UINT8) / 0 degrees (UINT16, as the stock firmware)."""
    radar.send(OP_RESPONSE, attr.to_bytes(2, "big"))
    answer = radar.expect_frame()
    assert answer.op == OP_READ
    assert answer.payload == value


def test_unacknowledged_configuration_restarts_on_heartbeat(radar: FakeRadar) -> None:
    radar.heartbeat()
    first = radar.expect_frame()
    assert first.attr == ATTR_FIRST
    # Sent three times in total, then given up.
    for _ in range(2):
        assert radar.expect_frame(timeout=1.0).payload == first.payload
    radar.expect_silence(1.0)
    radar.wait_log(r"Radar did not acknowledge 0x0122")

    radar.heartbeat()
    assert radar.expect_frame().attr == ATTR_FIRST


def test_reports_acknowledged_while_a_write_waits(radar: FakeRadar) -> None:
    """An unanswered write is resent for 1.5 s; the radar's own reports cannot wait that long."""
    radar.heartbeat()
    write = radar.expect_frame()
    assert write.op == OP_WRITE

    radar.report(ATTR_PRESENCE_DETECT, TYPE_UINT8, b"\x01")
    ack = radar.expect_frame(timeout=0.3)
    assert (ack.op, ack.attr) == (OP_ACK, ATTR_PRESENCE_DETECT)
    radar.send(OP_RESPONSE, ATTR_DEVICE_DIRECTION.to_bytes(2, "big"))
    assert radar.expect_frame(timeout=0.3).op == OP_READ

    # Neither counts as an answer to the write or as one of its resends.
    assert radar.expect_frame(timeout=1.0).payload == write.payload
    radar.ack(write)
    assert radar.expect_frame().attr == EXPECTED_CONFIG[1]


def test_watchdog_reconfigures_after_silence(radar: FakeRadar) -> None:
    radar.configure()
    radar.wait_log(r"No data from radar", timeout=RADAR_TIMEOUT_S + 3)
    radar.wait_log(r"'Presence' >> UNKNOWN")

    radar.heartbeat()
    assert radar.expect_frame().attr == ATTR_FIRST

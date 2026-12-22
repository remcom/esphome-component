"""Display content, decoded from what is written to the panel over the fake I2C bus.

Build:  esphome compile tests/components/shelly_ht_gen3/test-fake-bus.host.yaml
Run:    pytest tests/shelly_ht_gen3/test_host_build.py --host-builds -v
"""

from collections.abc import Callable
import time

I2C_PATH = "/tmp/shelly-ht-gen3-i2c"
REG_FRAMEBUFFER = 0x18
FB_SIZE = 17

# Segments A-G per digit, from shelly_ht_gen3.h
BIG_DIGITS = [
    (41, 129, 128, 43, 21, 20, 42),
    (95, 91, 92, 94, 96, 127, 93),
    (89, 85, 51, 87, 88, 90, 86),
]
SEGMENT_DECIMAL_POINT = 50
SEGMENTS_BATTERY = [4, 3, 2, 1, 0]  # bars 1-4, frame
GLYPHS = {0x00: " ", 0x01: "-", 0x30: "1", 0x6D: "2"}


def is_black(framebuffer: bytes, segment: int) -> bool:
    return not framebuffer[segment // 8] & (0x80 >> segment % 8)


def read_digit(framebuffer: bytes, segments: tuple[int, ...]) -> str:
    code = 0
    for segment in segments:
        code = code << 1 | is_black(framebuffer, segment)
    return GLYPHS.get(code, "?")


def test_first_drawing_is_complete(
    start_host_program: Callable, fake_i2c: Callable
) -> None:
    """The first content drawn has the battery level, and -12.3 degrees is shown as -12."""
    drawn: list[bytes] = []

    def panel(_address: int, written: bytes, read_length: int) -> bytes:
        if written and written[0] == REG_FRAMEBUFFER:
            framebuffer = written[1 : 1 + FB_SIZE]
            if framebuffer != b"\xff" * FB_SIZE:  # blank in the clearing passes
                drawn.append(framebuffer)
        return bytes(read_length)

    fake_i2c(I2C_PATH, panel)
    program = start_host_program("shelly_ht_gen3", "shelly-ht-gen3-fake-bus-host")
    program.wait_log(r"Drawing -12\.3", timeout=10)
    time.sleep(2)

    assert drawn
    first = drawn[0]
    assert "".join(read_digit(first, digit) for digit in BIG_DIGITS) == "-12"
    assert not is_black(first, SEGMENT_DECIMAL_POINT)
    # 2.4 V x 2.263 = 5.43 V of 4-6 V: 72 %, three bars
    battery = [is_black(first, segment) for segment in SEGMENTS_BATTERY]
    assert battery == [True, True, True, False, True]

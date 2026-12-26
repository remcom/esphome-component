"""Display content, decoded from what is written to the panel over the fake I2C bus.

Build:  esphome compile tests/components/shelly_ht_gen3/test-fake-bus.host.yaml
Run:    pytest tests/shelly_ht_gen3/test_host_build.py --host-builds -v
"""

from collections.abc import Callable
import time
from typing import Any

import pytest

API_PORT = 6066
I2C_PATH = "/tmp/shelly-ht-gen3-i2c"
REG_FRAMEBUFFER = 0x18
FB_SIZE = 17

# Segments A-G per digit, from shelly_ht_gen3.h
BIG_DIGITS = [
    (41, 129, 128, 43, 21, 20, 42),
    (95, 91, 92, 94, 96, 127, 93),
    (89, 85, 51, 87, 88, 90, 86),
]
CLOCK_DIGITS = [
    (12, 26, 32, 28, 19, 17, 29),
    (13, 23, 35, 37, 36, 24, 34),
    (14, 18, 44, 131, 40, 22, 39),
    (8, 7, 9, 11, 30, 15, 10),
]
HUMIDITY_DIGITS = [(55, 58, 61, 62, 60, 57, 59), (74, 76, 75, 72, 71, 56, 73)]
SEGMENT_DECIMAL_POINT = 50
SEGMENTS_BATTERY = [4, 3, 2, 1, 0]  # bars 1-4, frame
GLYPHS = {0x00: " ", 0x01: "-", 0x30: "1", 0x6D: "2", 0x0E: "L", 0x1D: "o"}


def is_black(framebuffer: bytes, segment: int) -> bool:
    return not framebuffer[segment // 8] & (0x80 >> segment % 8)


def read_digit(framebuffer: bytes, segments: tuple[int, ...]) -> str:
    code = 0
    for segment in segments:
        code = code << 1 | is_black(framebuffer, segment)
    return GLYPHS.get(code, "?")


def read_digits(framebuffer: bytes, digits: list[tuple[int, ...]]) -> str:
    return "".join(read_digit(framebuffer, digit) for digit in digits)


@pytest.fixture
def display(
    start_host_program: Callable, fake_i2c: Callable
) -> tuple[Any, list[bytes]]:
    """The running program and the framebuffers it draws."""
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
    return program, drawn


def test_first_drawing_is_complete(display: tuple[Any, list[bytes]]) -> None:
    """The first content drawn has the battery level, and -12.3 degrees is shown as -12."""
    first = display[1][0]
    assert read_digits(first, BIG_DIGITS) == "-12"
    assert not is_black(first, SEGMENT_DECIMAL_POINT)
    # 2.4 V x 2.263 = 5.43 V of 4-6 V: 72 %, three bars
    battery = [is_black(first, segment) for segment in SEGMENTS_BATTERY]
    assert battery == [True, True, True, False, True]


def test_unknown_readings_shown_as_dashes(
    display: tuple[Any, list[bytes]], press_button: Callable
) -> None:
    """The old reading must not stay on the display as if it were current."""
    program, drawn = display
    press_button(API_PORT, "Unknown readings")
    program.wait_log(r"Drawing nan", timeout=3)
    time.sleep(2)
    assert read_digits(drawn[-1], BIG_DIGITS) == "-- "
    assert read_digits(drawn[-1], HUMIDITY_DIGITS) == "--"
    assert not is_black(drawn[-1], SEGMENT_DECIMAL_POINT)


def test_three_digit_temperature_and_min_change(
    display: tuple[Any, list[bytes]], press_button: Callable
) -> None:
    program, drawn = display
    press_button(API_PORT, "Hot")
    program.wait_log(r"Drawing 112\.4", timeout=3)
    time.sleep(2)
    assert read_digits(drawn[-1], BIG_DIGITS) == "112"
    assert not is_black(drawn[-1], SEGMENT_DECIMAL_POINT)

    # temperature_min_change: 0.5 °C, from what is shown
    press_button(API_PORT, "Slightly hotter")
    time.sleep(2)
    assert program.count_log(r"Drawing 112\.7") == 0
    press_button(API_PORT, "Hotter")
    program.wait_log(r"Drawing 112\.9", timeout=3)


def test_low_battery_warning(
    display: tuple[Any, list[bytes]], press_button: Callable
) -> None:
    program, drawn = display
    press_button(API_PORT, "Drain battery")
    program.wait_log(r"battery 1 \(low\)", timeout=4)
    time.sleep(2)
    assert read_digits(drawn[-1], CLOCK_DIGITS) == " Lo "
    battery = [is_black(drawn[-1], segment) for segment in SEGMENTS_BATTERY]
    assert battery == [False] * 4 + [True]

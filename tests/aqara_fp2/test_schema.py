"""Schema validation tests — run without hardware, requires esphome installed."""

from collections.abc import Callable
import importlib
from types import ModuleType

import pytest

import esphome.config_validation as cv
import esphome.final_validate as fv
from esphome.types import ConfigType

EMPTY_ROW = ". " * 13 + "."
EMPTY_GRID = "\n".join([EMPTY_ROW] * 14)


def grid_with(*cells: tuple[int, int]) -> str:
    """A 14x14 grid with the given (row, col) cells active."""
    rows = [["."] * 14 for _ in range(14)]
    for row, col in cells:
        rows[row][col] = "X"
    return "\n".join(" ".join(row) for row in rows)


@pytest.fixture
def aqara_fp2(load_component: Callable[[str], ModuleType]) -> ModuleType:
    return load_component("aqara_fp2")


@pytest.fixture
def schema(aqara_fp2: ModuleType) -> Callable[[ConfigType], ConfigType]:
    return aqara_fp2.CONFIG_SCHEMA


def test_minimal_config_accepted(schema: Callable[[ConfigType], ConfigType]) -> None:
    result = schema({})
    assert result["mounting_position"].enum_value == 0x01
    assert result["presence_sensitivity"].enum_value == 2
    assert result["left_right_reverse"] is False
    assert result["radar_timeout"].total_milliseconds == 60000
    assert result["motion_timeout"].total_milliseconds == 30000
    assert result["target_update_interval"].total_milliseconds == 0
    assert "accel" not in result


def test_radar_timeout_zero_disables(
    schema: Callable[[ConfigType], ConfigType],
) -> None:
    assert schema({"radar_timeout": "0s"})["radar_timeout"].total_milliseconds == 0


def test_accel_defaults(schema: Callable[[ConfigType], ConfigType]) -> None:
    accel = schema({"accel": {}})["accel"]
    assert accel["address"] == 0x27


def test_accel_has_no_update_interval(
    schema: Callable[[ConfigType], ConfigType],
) -> None:
    """The sample interval is fixed: the stock firmware's debounce counts depend on it."""
    with pytest.raises(cv.Invalid):
        schema({"accel": {"update_interval": "1s"}})


def test_grid_bit_layout(aqara_fp2: ModuleType) -> None:
    """Input columns 0..13 map to bits 13..0 (2-column offset); each row is 2 big-endian bytes."""
    grid = aqara_fp2.parse_ascii_grid(grid_with((0, 0), (1, 13)))
    assert len(grid) == 40
    assert grid[0:2] == [0x20, 0x00]
    assert grid[2:4] == [0x00, 0x01]
    assert not any(grid[4:])


def test_grid_accepts_dash_and_no_spaces(aqara_fp2: ModuleType) -> None:
    rows = ["X" + "-" * 13] + ["." * 14] * 13
    assert aqara_fp2.parse_ascii_grid("\n".join(rows))[0:2] == [0x20, 0x00]


@pytest.mark.parametrize(
    ("grid", "match"),
    [
        ("\n".join([EMPTY_ROW] * 13), "exactly 14 rows"),
        ("\n".join([EMPTY_ROW] * 13 + [EMPTY_ROW + " ."]), "Row 14 must have 14"),
        ("\n".join([EMPTY_ROW.replace(".", "o", 1)] + [EMPTY_ROW] * 13), "'o'"),
    ],
)
def test_invalid_grid_rejected(aqara_fp2: ModuleType, grid: str, match: str) -> None:
    with pytest.raises(cv.Invalid, match=match):
        aqara_fp2.parse_ascii_grid(grid)


def test_zone_defaults(schema: Callable[[ConfigType], ConfigType]) -> None:
    zone = schema({"zones": [{"grid": EMPTY_GRID}]})["zones"][0]
    assert zone["sensitivity"].enum_value == 2


def test_zone_entities_not_on_hub(schema: Callable[[ConfigType], ConfigType]) -> None:
    """Zone entities belong on the binary_sensor platform (zone_<n>), not under zones."""
    with pytest.raises(cv.Invalid):
        schema({"zones": [{"grid": EMPTY_GRID, "presence": {"name": "Sofa"}}]})


def test_zone_count_limited(
    schema: Callable[[ConfigType], ConfigType], aqara_fp2: ModuleType
) -> None:
    """Zone ids index the radar's 32-entry activation list."""
    zones = [{"grid": EMPTY_GRID}] * aqara_fp2.MAX_ZONES
    assert schema({"zones": zones})
    with pytest.raises(cv.Invalid):
        schema({"zones": [*zones, {"grid": EMPTY_GRID}]})


@pytest.mark.parametrize(
    ("cells", "area"),
    [
        ([], (0, 0, 0, 0)),
        ([(0, 2), (0, 3), (1, 2), (1, 3)], (3, 1, 4, 2)),
        ([(13, 13)], (14, 14, 14, 14)),
        ([(0, 0), (1, 1)], None),
    ],
)
def test_grid_to_area(
    aqara_fp2: ModuleType,
    cells: list[tuple[int, int]],
    area: tuple[int, int, int, int] | None,
) -> None:
    grid = aqara_fp2.parse_ascii_grid(grid_with(*cells))
    assert aqara_fp2.grid_to_area(grid) == area


def test_zone_numbers_need_a_rectangle(aqara_fp2: ModuleType) -> None:
    module = importlib.import_module("components.aqara_fp2.number")
    grid = aqara_fp2.parse_ascii_grid(grid_with((0, 0), (1, 1)))
    full_config = {"aqara_fp2": {"zones": [{"grid": grid}, {}]}}
    _final_validate(module, full_config, {"zone_2": {}})
    with pytest.raises(cv.Invalid, match="rectangle"):
        _final_validate(module, full_config, {"zone_1": {}})


def test_require_accel_for(aqara_fp2: ModuleType) -> None:
    """Accelerometer entities resolve the accelerometer ID; radar-only entries do not."""
    validate = aqara_fp2.require_accel_for("vibration")
    assert aqara_fp2.CONF_AQARA_FP2_ACCEL_ID not in validate({"presence": {}})
    result = validate({"vibration": {}})
    assert aqara_fp2.CONF_AQARA_FP2_ACCEL_ID in result


def _final_validate(
    platform: ModuleType, full_config: dict, config: ConfigType
) -> None:
    token = fv.full_config.set(full_config)
    try:
        platform.FINAL_VALIDATE_SCHEMA(config)
    finally:
        fv.full_config.reset(token)


@pytest.mark.usefixtures("aqara_fp2")
@pytest.mark.parametrize("platform", ["binary_sensor", "number", "select"])
def test_zone_entities_need_a_defined_zone(platform: str) -> None:
    module = importlib.import_module(f"components.aqara_fp2.{platform}")
    full_config = {"aqara_fp2": {"zones": [{}]}}
    _final_validate(module, full_config, {"zone_1": {}})
    with pytest.raises(cv.Invalid, match="zone_2"):
        _final_validate(module, full_config, {"zone_2": {}})


@pytest.mark.usefixtures("aqara_fp2")
def test_sensitivity_options_follow_the_radar_values() -> None:
    module = importlib.import_module("components.aqara_fp2.select")
    assert module.OPTIONS == ["low", "medium", "high"]


@pytest.mark.parametrize(
    ("options", "mode"),
    [
        ({"zones": [{"grid": EMPTY_GRID}]}, "zone_detection"),
        ({"exit_grid": EMPTY_GRID}, "zone_detection"),
        ({"ai_person_detection": False}, "zone_detection"),
        ({"fall_sensitivity": "high"}, "fall_detection"),
        ({"ceiling_height": "2.6m"}, "fall_detection"),
        ({"ceiling_height": "2.6m"}, "sleep"),
        ({"bed": {}}, "sleep"),
    ],
)
def test_options_belong_to_a_mode(
    aqara_fp2: ModuleType, options: ConfigType, mode: str
) -> None:
    (key,) = options
    aqara_fp2.CONFIG_SCHEMA({"mode": mode, **options})
    for other in set(aqara_fp2.MODES) - set(aqara_fp2.MODE_OPTIONS[key]):
        with pytest.raises(cv.Invalid, match=key):
            aqara_fp2.CONFIG_SCHEMA({"mode": other, **options})


def test_mode_distances(schema: Callable[[ConfigType], ConfigType]) -> None:
    config = schema({"mode": "sleep", "ceiling_height": "2.6m", "bed": {}})
    assert config["ceiling_height"] == 260
    bed = config["bed"]
    assert (bed["width"], bed["length"]) == (200, 200)
    assert bed["position"].enum_value == 0
    with pytest.raises(cv.Invalid):
        schema({"mode": "sleep", "bed": {"width": "5m"}})
    with pytest.raises(cv.Invalid):
        schema({"mode": "sleep", "ceiling_height": "1m"})


@pytest.mark.usefixtures("aqara_fp2")
@pytest.mark.parametrize(
    ("platform", "key", "mode"),
    [
        ("binary_sensor", "fall", "fall_detection"),
        ("sensor", "heart_rate", "sleep"),
        ("sensor", "breathing_rate", "sleep"),
        ("text_sensor", "sleep_state", "sleep"),
        ("text_sensor", "target_1", "zone_detection"),
        ("number", "interference_area", "zone_detection"),
    ],
)
def test_entities_belong_to_a_mode(platform: str, key: str, mode: str) -> None:
    module = importlib.import_module(f"components.aqara_fp2.{platform}")
    for candidate in ("zone_detection", "fall_detection", "sleep"):
        full_config = {"aqara_fp2": {"mode": candidate}}
        if candidate == mode:
            _final_validate(module, full_config, {key: {}})
        else:
            with pytest.raises(cv.Invalid, match=key):
                _final_validate(module, full_config, {key: {}})


def test_invert_grid(aqara_fp2: ModuleType) -> None:
    grid = aqara_fp2.parse_ascii_grid(grid_with((0, 0), (13, 13)))
    inverted = aqara_fp2.invert_grid(grid)
    assert sum(byte.bit_count() for byte in inverted) == 14 * 14 - 2
    assert aqara_fp2.invert_grid(inverted) == grid


def test_area_numbers_need_a_rectangle(aqara_fp2: ModuleType) -> None:
    """The room is what the edge grid leaves free, so that has to be the rectangle."""
    module = importlib.import_module("components.aqara_fp2.number")
    corners = aqara_fp2.parse_ascii_grid(grid_with((0, 0), (13, 13)))
    border = aqara_fp2.parse_ascii_grid(
        grid_with(
            *((r, c) for r in range(14) for c in range(14) if {r, c} & {0, 13}),
        )
    )
    hub = {"exit_grid": corners, "edge_grid": border}
    _final_validate(module, {"aqara_fp2": hub}, {"room_area": {}})
    with pytest.raises(cv.Invalid, match="exit_grid has to be one"):
        _final_validate(module, {"aqara_fp2": hub}, {"exit_area": {}})
    hub = {"exit_grid": border, "edge_grid": corners}
    with pytest.raises(cv.Invalid, match="leave a rectangle free"):
        _final_validate(module, {"aqara_fp2": hub}, {"room_area": {}})

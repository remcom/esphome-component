from esphome import pins
import esphome.codegen as cg
from esphome.components import i2c, uart
import esphome.config_validation as cv
from esphome.const import (
    CONF_ID,
    CONF_LENGTH,
    CONF_MODE,
    CONF_POSITION,
    CONF_RESET_PIN,
    CONF_SENSITIVITY,
    CONF_WIDTH,
)
from esphome.core import CORE
import esphome.final_validate as fv
from esphome.types import ConfigType

CODEOWNERS = ["@remcom"]
DEPENDENCIES = ["uart"]
DOMAIN = "aqara_fp2"

aqara_fp2_ns = cg.esphome_ns.namespace("aqara_fp2")
FP2Component = aqara_fp2_ns.class_("FP2Component", cg.Component, uart.UARTDevice)
FP2Accel = aqara_fp2_ns.class_("FP2Accel", cg.Component, i2c.I2CDevice)
LocationReportSwitch = aqara_fp2_ns.class_("LocationReportSwitch")
GridType = aqara_fp2_ns.enum("GridType")
RadarMode = aqara_fp2_ns.enum("RadarMode", is_class=True)

CONF_AQARA_FP2_ID = "aqara_fp2_id"
CONF_AQARA_FP2_ACCEL_ID = "aqara_fp2_accel_id"

CONF_ACCEL = "accel"
CONF_AI_PERSON_DETECTION = "ai_person_detection"
CONF_BED = "bed"
CONF_CEILING_HEIGHT = "ceiling_height"
CONF_FALL_SENSITIVITY = "fall_sensitivity"
CONF_MATTRESS_HEIGHT = "mattress_height"
CONF_MOUNTING_POSITION = "mounting_position"
CONF_LEFT_RIGHT_REVERSE = "left_right_reverse"
CONF_PRESENCE_SENSITIVITY = "presence_sensitivity"
CONF_INTERFERENCE_GRID = "interference_grid"
CONF_EXIT_GRID = "exit_grid"
CONF_EDGE_GRID = "edge_grid"
CONF_TARGET_UPDATE_INTERVAL = "target_update_interval"
CONF_ZONES = "zones"
CONF_GRID = "grid"
CONF_PRESENCE = "presence"
CONF_RADAR_TIMEOUT = "radar_timeout"
CONF_MOTION_TIMEOUT = "motion_timeout"

# The stock FP2 firmware talks to the radar at 890000 baud, 8N1.
RADAR_BAUD_RATE = 890000

# Address of the accelerometer on the FP2's internal I2C bus.
ACCEL_DEFAULT_ADDRESS = 0x27

MOUNTING_POSITIONS = {
    "wall": 0x01,
    "left_corner": 0x02,
    "right_corner": 0x03,
}

GRID_TYPES = {
    CONF_INTERFERENCE_GRID: GridType.GRID_TYPE_INTERFERENCE,
    CONF_EXIT_GRID: GridType.GRID_TYPE_EXIT,
    CONF_EDGE_GRID: GridType.GRID_TYPE_EDGE,
}

SENSITIVITY_LEVELS = {
    "low": 1,
    "medium": 2,
    "high": 3,
}

MODE_ZONE_DETECTION = "zone_detection"
MODE_FALL_DETECTION = "fall_detection"
MODE_SLEEP = "sleep"

MODES = {
    MODE_ZONE_DETECTION: RadarMode.RADAR_MODE_ZONE_DETECTION,
    MODE_FALL_DETECTION: RadarMode.RADAR_MODE_FALL_DETECTION,
    MODE_SLEEP: RadarMode.RADAR_MODE_SLEEP,
}

# Where the bed is relative to the sensor: in front of it, or a quarter of its width to one side.
# Which side is which has not been confirmed.
BED_POSITIONS = {
    "center": 0,
    "side_1": 1,
    "side_2": 2,
}

# Hub options that only one or some of the modes use
MODE_OPTIONS = {
    CONF_AI_PERSON_DETECTION: (MODE_ZONE_DETECTION,),
    CONF_INTERFERENCE_GRID: (MODE_ZONE_DETECTION,),
    CONF_EXIT_GRID: (MODE_ZONE_DETECTION,),
    CONF_EDGE_GRID: (MODE_ZONE_DETECTION,),
    CONF_ZONES: (MODE_ZONE_DETECTION,),
    CONF_FALL_SENSITIVITY: (MODE_FALL_DETECTION,),
    CONF_CEILING_HEIGHT: (MODE_FALL_DETECTION, MODE_SLEEP),
    CONF_BED: (MODE_SLEEP,),
}

# Zone ids are indexes into the radar's 32-entry zone activation list (MAX_ZONES in aqara_fp2.h).
MAX_ZONES = 30

# Active detection grid geometry. Users describe a 14x14 area which occupies rows 0-13 and
# columns 2-15 of the radar's native 20-row x 16-column (320-bit / 40-byte) map.
GRID_INPUT_ROWS = 14
GRID_INPUT_COLS = 14
GRID_COL_OFFSET = 2
GRID_SIZE = 40


def parse_ascii_grid(value: object) -> list[int]:
    """Parse a 14x14 ASCII grid into the radar's 40-byte map.

    'x'/'X' mark an active cell; '.'/'-' mark an inactive cell. Spaces are ignored.
    """
    value = cv.string(value)
    lines = [line.strip() for line in value.strip().splitlines() if line.strip()]
    if len(lines) != GRID_INPUT_ROWS:
        raise cv.Invalid(
            f"Grid must have exactly {GRID_INPUT_ROWS} rows, got {len(lines)}"
        )

    grid = bytearray(GRID_SIZE)
    for row, line in enumerate(lines):
        cells = line.replace(" ", "")
        if len(cells) != GRID_INPUT_COLS:
            raise cv.Invalid(
                f"Row {row + 1} must have {GRID_INPUT_COLS} cells, got {len(cells)}: '{cells}'"
            )
        row_bits = 0
        for col, char in enumerate(cells):
            if char in ("x", "X"):
                # Bit 15 is column 0; the active area starts GRID_COL_OFFSET columns in.
                row_bits |= 1 << (15 - (col + GRID_COL_OFFSET))
            elif char not in (".", "-"):
                raise cv.Invalid(f"Invalid grid character '{char}' in row {row + 1}")
        grid[row * 2] = (row_bits >> 8) & 0xFF
        grid[row * 2 + 1] = row_bits & 0xFF
    return list(grid)


def grid_to_area(grid: list[int]) -> tuple[int, int, int, int] | None:
    """Corners (x1, y1, x2, y2) of a rectangular grid, in cells from 1; None for another shape.

    An empty grid is (0, 0, 0, 0): no zone.
    """
    cells = [
        (col - GRID_COL_OFFSET + 1, row + 1)
        for row in range(GRID_INPUT_ROWS)
        for col in range(16)
        if (grid[row * 2] << 8 | grid[row * 2 + 1]) & 1 << (15 - col)
    ]
    if not cells:
        return (0, 0, 0, 0)
    columns = [x for x, _ in cells]
    rows = [y for _, y in cells]
    x1, y1, x2, y2 = min(columns), min(rows), max(columns), max(rows)
    if len(cells) != (x2 - x1 + 1) * (y2 - y1 + 1):
        return None
    return (x1, y1, x2, y2)


def invert_grid(grid: list[int]) -> list[int]:
    """The cells of the 14x14 area that are not in `grid`."""
    area = (1 << GRID_INPUT_COLS) - 1
    inverted = [0] * GRID_SIZE
    for row in range(GRID_INPUT_ROWS):
        bits = ~(grid[row * 2] << 8 | grid[row * 2 + 1]) & area
        inverted[row * 2] = bits >> 8
        inverted[row * 2 + 1] = bits & 0xFF
    return inverted


def require_mode(modes: tuple[str, ...], *keys: str):
    """Platform final validator: `keys` need the radar to run in one of `modes`."""

    def validator(config: ConfigType) -> None:
        hub = fv.full_config.get().get(DOMAIN, {})
        mode = hub.get(CONF_MODE, MODE_ZONE_DETECTION)
        for key in keys:
            if key in config and mode not in modes:
                raise cv.Invalid(
                    f"{key} needs {DOMAIN} with '{CONF_MODE}: {' or '.join(modes)}'",
                    path=[key],
                )

    return validator


def _validate_mode_options(config: ConfigType) -> ConfigType:
    for key, modes in MODE_OPTIONS.items():
        if key in config and config[CONF_MODE] not in modes:
            raise cv.Invalid(
                f"{key} is only used with '{CONF_MODE}: {' or '.join(modes)}'",
                path=[key],
            )
    return config


def _centimeters(minimum: float, maximum: float) -> cv.All:
    """A distance between `minimum` and `maximum` meters, in whole cm."""
    return cv.All(
        cv.distance,
        cv.Range(min=minimum, max=maximum),
        lambda value: round(value * 100),
    )


def require_accel_for(*keys: str):
    """Platform validator: resolve the accelerometer ID when any of `keys` is configured.

    Fails with a missing-ID error when an accelerometer entity is configured without an
    `accel:` block, while radar-only platform entries need no accelerometer at all.
    """
    accel_id_schema = cv.Schema(
        {cv.GenerateID(CONF_AQARA_FP2_ACCEL_ID): cv.use_id(FP2Accel)},
        extra=cv.ALLOW_EXTRA,
    )

    def validator(config: ConfigType) -> ConfigType:
        if any(key in config for key in keys):
            return accel_id_schema(config)
        return config

    return validator


ZONE_SCHEMA = cv.Schema(
    {
        cv.Optional(CONF_SENSITIVITY, default="medium"): cv.enum(SENSITIVITY_LEVELS),
        # Not needed for a zone that is drawn with the number platform
        cv.Optional(CONF_GRID): parse_ascii_grid,
    }
)

# The limits and defaults of the radar's sleep firmware
BED_SCHEMA = cv.Schema(
    {
        cv.Optional(CONF_WIDTH, default="2m"): _centimeters(0.5, 4),
        cv.Optional(CONF_LENGTH, default="2m"): _centimeters(0.5, 4),
        cv.Optional(CONF_POSITION, default="center"): cv.enum(BED_POSITIONS),
        cv.Optional(CONF_MATTRESS_HEIGHT): _centimeters(0.01, 1.5),
    }
)

ACCEL_SCHEMA = (
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(FP2Accel),
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(i2c.i2c_device_schema(ACCEL_DEFAULT_ADDRESS))
)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(FP2Component),
            cv.Optional(CONF_ACCEL): ACCEL_SCHEMA,
            cv.Optional(CONF_RESET_PIN): pins.gpio_output_pin_schema,
            cv.Optional(CONF_MODE, default=MODE_ZONE_DETECTION): cv.enum(
                MODES, lower=True
            ),
            cv.Optional(CONF_AI_PERSON_DETECTION): cv.boolean,
            cv.Optional(CONF_FALL_SENSITIVITY): cv.enum(SENSITIVITY_LEVELS),
            cv.Optional(CONF_CEILING_HEIGHT): _centimeters(1.5, 4),
            cv.Optional(CONF_BED): BED_SCHEMA,
            cv.Optional(CONF_MOUNTING_POSITION, default="wall"): cv.enum(
                MOUNTING_POSITIONS
            ),
            cv.Optional(CONF_LEFT_RIGHT_REVERSE, default=False): cv.boolean,
            cv.Optional(CONF_PRESENCE_SENSITIVITY, default="medium"): cv.enum(
                SENSITIVITY_LEVELS
            ),
            cv.Optional(CONF_INTERFERENCE_GRID): parse_ascii_grid,
            cv.Optional(CONF_EXIT_GRID): parse_ascii_grid,
            cv.Optional(CONF_EDGE_GRID): parse_ascii_grid,
            cv.Optional(
                CONF_RADAR_TIMEOUT, default="60s"
            ): cv.positive_time_period_milliseconds,
            cv.Optional(
                CONF_MOTION_TIMEOUT, default="30s"
            ): cv.positive_time_period_milliseconds,
            # Least time between two positions of a target; the radar reports several times per second
            cv.Optional(
                CONF_TARGET_UPDATE_INTERVAL, default="0ms"
            ): cv.positive_time_period_milliseconds,
            cv.Optional(CONF_ZONES): cv.All(
                cv.ensure_list(ZONE_SCHEMA), cv.Length(max=MAX_ZONES)
            ),
        }
    )
    .extend(uart.UART_DEVICE_SCHEMA)
    .extend(cv.COMPONENT_SCHEMA),
    _validate_mode_options,
    cv.require_esphome_version(2026, 12, 0),
)


def zone_key(index: int) -> str:
    """Config key of the zone at 0-based `index` (zones are numbered from 1)."""
    return f"zone_{index + 1}"


def validate_zone_keys(config: ConfigType) -> None:
    """Platform final validator: every `zone_<n>` key must have a zone in the hub."""
    zone_count = len(fv.full_config.get().get(DOMAIN, {}).get(CONF_ZONES, []))
    for index in range(zone_count, MAX_ZONES):
        if zone_key(index) in config:
            raise cv.Invalid(
                f"{zone_key(index)} refers to a zone that is not defined under "
                f"{DOMAIN}: zones ({zone_count} defined)",
                path=[zone_key(index)],
            )


def _final_validate(config: ConfigType) -> None:
    # The host UART only supports standard baud rates, so host builds (used for clang-tidy) are
    # exempt from the radar's baud rate.
    uart.final_validate_device_schema(
        DOMAIN,
        baud_rate=None if CORE.is_host else RADAR_BAUD_RATE,
        require_tx=True,
        require_rx=True,
        parity="NONE",
        stop_bits=1,
    )(config)

    zone_numbers = {
        key
        for entry in fv.platform_entries(domain="number", platform=DOMAIN)
        for key in entry
    }
    for index, zone in enumerate(config.get(CONF_ZONES, [])):
        if CONF_GRID not in zone and zone_key(index) not in zone_numbers:
            raise cv.Invalid(
                f"A zone needs a '{CONF_GRID}', or {zone_key(index)} numbers on the number platform",
                path=[CONF_ZONES, index],
            )


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config: ConfigType) -> None:
    var = cg.new_Pvariable(config[CONF_ID])
    # Zones are created before the first await, so the binary_sensor platform (which waits for this
    # variable) always finds them when it attaches zone entities by index.
    if zones := config.get(CONF_ZONES):
        cg.add(var.init_zones(len(zones)))
        for zone in zones:
            grid = zone.get(CONF_GRID, [0] * GRID_SIZE)
            cg.add(var.add_zone(grid, zone[CONF_SENSITIVITY]))

    # Not uart.new_uart_component(): it awaits before the zones above could be added
    await cg.register_component(var, config)
    await uart.register_uart_device(var, config)

    if (accel_config := config.get(CONF_ACCEL)) is not None:
        cg.add_define("USE_AQARA_FP2_ACCEL")
        accel = await i2c.new_i2c_component(accel_config)
        cg.add(var.set_accel(accel))
    if (reset_pin := config.get(CONF_RESET_PIN)) is not None:
        cg.add(var.set_reset_pin(await cg.gpio_pin_expression(reset_pin)))

    mode = config[CONF_MODE]
    cg.add(var.set_mode(mode))
    cg.add_optional(var.set_ai_person_detection, config.get(CONF_AI_PERSON_DETECTION))
    cg.add_optional(var.set_fall_sensitivity, config.get(CONF_FALL_SENSITIVITY))
    cg.add_optional(var.set_ceiling_height, config.get(CONF_CEILING_HEIGHT))
    if mode == MODE_SLEEP:
        bed = config.get(CONF_BED) or BED_SCHEMA({})
        cg.add(var.set_bed(bed[CONF_WIDTH], bed[CONF_LENGTH], bed[CONF_POSITION]))
        cg.add_optional(var.set_mattress_height, bed.get(CONF_MATTRESS_HEIGHT))

    cg.add(var.set_mounting_position(config[CONF_MOUNTING_POSITION]))
    cg.add(var.set_left_right_reverse(config[CONF_LEFT_RIGHT_REVERSE]))
    cg.add(var.set_presence_sensitivity(config[CONF_PRESENCE_SENSITIVITY]))
    cg.add(var.set_radar_timeout(config[CONF_RADAR_TIMEOUT].total_milliseconds))
    cg.add(
        var.set_target_update_interval(
            config[CONF_TARGET_UPDATE_INTERVAL].total_milliseconds
        )
    )
    cg.add(var.set_motion_timeout(config[CONF_MOTION_TIMEOUT].total_milliseconds))

    for key, grid_type in GRID_TYPES.items():
        if (grid := config.get(key)) is not None:
            cg.add(var.set_grid(grid_type, grid))

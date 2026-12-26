import esphome.codegen as cg
from esphome.components import number
import esphome.config_validation as cv
from esphome.const import CONF_ID, ENTITY_CATEGORY_CONFIG
import esphome.final_validate as fv
from esphome.types import ConfigType

from . import (
    CONF_AQARA_FP2_ID,
    CONF_EDGE_GRID,
    CONF_EXIT_GRID,
    CONF_GRID,
    CONF_INTERFERENCE_GRID,
    CONF_ZONES,
    DOMAIN,
    GRID_INPUT_COLS,
    GRID_INPUT_ROWS,
    GRID_TYPES,
    MAX_ZONES,
    MODE_ZONE_DETECTION,
    FP2Component,
    grid_to_area,
    invert_grid,
    require_mode,
    validate_zone_keys,
    zone_key,
)

DEPENDENCIES = ["aqara_fp2"]

CONF_EXIT_AREA = "exit_area"
CONF_INTERFERENCE_AREA = "interference_area"
CONF_ROOM_AREA = "room_area"
CONF_X1 = "x1"
CONF_X2 = "x2"
CONF_Y1 = "y1"
CONF_Y2 = "y2"

# Corners of the zone in grid cells, in the order of ZoneArea in aqara_fp2.h
CORNERS = {
    CONF_X1: ("mdi:arrow-top-left-bold-box-outline", GRID_INPUT_COLS),
    CONF_Y1: ("mdi:arrow-top-left", GRID_INPUT_ROWS),
    CONF_X2: ("mdi:arrow-bottom-right-bold-box-outline", GRID_INPUT_COLS),
    CONF_Y2: ("mdi:arrow-bottom-right", GRID_INPUT_ROWS),
}

# Areas other than zones -> the grid they draw. The room is what the edge grid leaves free.
AREAS = {
    CONF_INTERFERENCE_AREA: CONF_INTERFERENCE_GRID,
    CONF_EXIT_AREA: CONF_EXIT_GRID,
    CONF_ROOM_AREA: CONF_EDGE_GRID,
}

ZONE_NUMBERS_SCHEMA = cv.Schema(
    {
        cv.Required(key): number.number_schema(
            number.ApplyNumber, entity_category=ENTITY_CATEGORY_CONFIG, icon=icon
        )
        for key, (icon, _) in CORNERS.items()
    }
)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ID): cv.declare_id(cg.EntityBase),
        cv.GenerateID(CONF_AQARA_FP2_ID): cv.use_id(FP2Component),
        **{cv.Optional(key): ZONE_NUMBERS_SCHEMA for key in AREAS},
        **{
            cv.Optional(zone_key(index)): ZONE_NUMBERS_SCHEMA
            for index in range(MAX_ZONES)
        },
    }
)


def _final_validate(config: ConfigType) -> None:
    require_mode((MODE_ZONE_DETECTION,), *AREAS)(config)
    validate_zone_keys(config)
    hub = fv.full_config.get()[DOMAIN]
    for key, grid_key in AREAS.items():
        if key not in config or (grid := hub.get(grid_key)) is None:
            continue
        if grid_to_area(invert_grid(grid) if key == CONF_ROOM_AREA else grid) is None:
            shape = "leave a rectangle free" if key == CONF_ROOM_AREA else "be one"
            raise cv.Invalid(
                f"The numbers can only describe a rectangle: {grid_key} has to {shape}. "
                "Change it, leave it out, or remove the numbers",
                path=[key],
            )
    for index, zone in enumerate(hub.get(CONF_ZONES, [])):
        if (
            zone_key(index) in config
            and (grid := zone.get(CONF_GRID)) is not None
            and grid_to_area(grid) is None
        ):
            raise cv.Invalid(
                f"The numbers can only describe a rectangle, but the grid of {zone_key(index)} "
                "is not one. Make it a rectangle, leave it out, or remove the numbers",
                path=[zone_key(index)],
            )


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config: ConfigType) -> None:
    hub = await cg.get_variable(config[CONF_AQARA_FP2_ID])
    numbers = number.sub_numbers(config, parent=hub)

    async def new_corners(area_config: ConfigType, apply: str) -> list[cg.MockObj]:
        return [
            await numbers.create(
                area_config[key],
                None,
                min_value=0,
                max_value=max_value,
                step=1,
                apply=apply,
                publish="before",
            )
            for key, (_, max_value) in CORNERS.items()
        ]

    for key, grid_key in AREAS.items():
        if (area_config := config.get(key)) is not None:
            grid_type = GRID_TYPES[grid_key]
            corners = await new_corners(area_config, f"update_grid_area({grid_type})")
            cg.add(hub.set_grid_numbers(grid_type, *corners))
    for index in range(MAX_ZONES):
        if (zone_config := config.get(zone_key(index))) is not None:
            corners = await new_corners(zone_config, f"update_zone_area({index})")
            cg.add(hub.set_zone_numbers(index, *corners))

import esphome.codegen as cg
from esphome.components import number
import esphome.config_validation as cv
from esphome.const import CONF_ID, ENTITY_CATEGORY_CONFIG
import esphome.final_validate as fv
from esphome.types import ConfigType

from . import (
    CONF_AQARA_FP2_ID,
    CONF_GRID,
    CONF_ZONES,
    DOMAIN,
    GRID_INPUT_COLS,
    GRID_INPUT_ROWS,
    MAX_ZONES,
    FP2Component,
    grid_to_area,
    validate_zone_keys,
    zone_key,
)

DEPENDENCIES = ["aqara_fp2"]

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
        **{
            cv.Optional(zone_key(index)): ZONE_NUMBERS_SCHEMA
            for index in range(MAX_ZONES)
        },
    }
)


def _final_validate(config: ConfigType) -> None:
    validate_zone_keys(config)
    for index, zone in enumerate(fv.full_config.get()[DOMAIN].get(CONF_ZONES, [])):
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
    for index in range(MAX_ZONES):
        if (zone_config := config.get(zone_key(index))) is None:
            continue
        corners = [
            await numbers.create(
                zone_config[key],
                None,
                min_value=0,
                max_value=max_value,
                step=1,
                apply=f"update_zone_area({index})",
                publish="before",
            )
            for key, (_, max_value) in CORNERS.items()
        ]
        cg.add(hub.set_zone_numbers(index, *corners))

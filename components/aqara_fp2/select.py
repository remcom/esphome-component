import esphome.codegen as cg
from esphome.components import select
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_SENSITIVITY, ENTITY_CATEGORY_CONFIG
from esphome.types import ConfigType

from . import (
    CONF_AQARA_FP2_ID,
    CONF_PRESENCE_SENSITIVITY,
    MAX_ZONES,
    SENSITIVITY_LEVELS,
    FP2Component,
    aqara_fp2_ns,
    validate_zone_keys,
    zone_key,
)

DEPENDENCIES = ["aqara_fp2"]

ICON_TUNE = "mdi:tune"

SensitivitySelect = aqara_fp2_ns.class_("SensitivitySelect", select.Select)

# In the order of the radar's values (see SensitivitySelect in aqara_fp2.cpp)
OPTIONS = sorted(SENSITIVITY_LEVELS, key=SENSITIVITY_LEVELS.get)

SENSITIVITY_SCHEMA = select.select_schema(
    SensitivitySelect, entity_category=ENTITY_CATEGORY_CONFIG, icon=ICON_TUNE
)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ID): cv.declare_id(cg.EntityBase),
        cv.GenerateID(CONF_AQARA_FP2_ID): cv.use_id(FP2Component),
        cv.Optional(CONF_PRESENCE_SENSITIVITY): SENSITIVITY_SCHEMA,
        **{
            cv.Optional(zone_key(index)): cv.Schema(
                {cv.Required(CONF_SENSITIVITY): SENSITIVITY_SCHEMA}
            )
            for index in range(MAX_ZONES)
        },
    }
)

FINAL_VALIDATE_SCHEMA = validate_zone_keys


async def _new_sensitivity_select(config: ConfigType, hub: cg.MockObj) -> cg.MockObj:
    var = await select.new_select(config, options=OPTIONS)
    await cg.register_parented(var, hub)
    return var


async def to_code(config: ConfigType) -> None:
    hub = await cg.get_variable(config[CONF_AQARA_FP2_ID])
    if (presence_config := config.get(CONF_PRESENCE_SENSITIVITY)) is not None:
        var = await _new_sensitivity_select(presence_config, hub)
        cg.add(hub.set_presence_sensitivity_select(var))
    for index in range(MAX_ZONES):
        if (zone_config := config.get(zone_key(index))) is not None:
            var = await _new_sensitivity_select(zone_config[CONF_SENSITIVITY], hub)
            cg.add(hub.set_zone_sensitivity_select(index, var))

import esphome.codegen as cg
from esphome.components import climate
import esphome.config_validation as cv
from esphome.const import UNIT_CELSIUS
import esphome.final_validate as fv
from esphome.types import ConfigType

from . import (
    CONF_ROOM_SENSOR,
    CONF_THERMIA_ITEC_ECO_ID,
    DOMAIN,
    ThermiaItecEco,
    thermia_itec_eco_ns,
)

DEPENDENCIES = ["thermia_itec_eco"]

HeatPumpClimate = thermia_itec_eco_ns.class_("HeatPumpClimate", climate.Climate)

CONFIG_SCHEMA = climate.climate_schema(
    HeatPumpClimate, fixed_temperature_unit=UNIT_CELSIUS
).extend({cv.GenerateID(CONF_THERMIA_ITEC_ECO_ID): cv.use_id(ThermiaItecEco)})


def _final_validate(config: ConfigType) -> None:
    hub = fv.get_declaring_config(config[CONF_THERMIA_ITEC_ECO_ID])
    if CONF_ROOM_SENSOR not in hub:
        raise cv.Invalid(
            "The setpoint can only be changed through the room sensor emulation: add a "
            f"{CONF_ROOM_SENSOR} block to {DOMAIN}"
        )


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config: ConfigType) -> None:
    cg.add_define("USE_THERMIA_ITEC_ECO_CLIMATE")
    hub = await cg.get_variable(config[CONF_THERMIA_ITEC_ECO_ID])
    var = await climate.new_climate(config)
    await cg.register_parented(var, hub)
    cg.add(hub.set_climate(var))

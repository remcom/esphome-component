import esphome.codegen as cg
from esphome.components import binary_sensor
import esphome.config_validation as cv
from esphome.const import DEVICE_CLASS_PROBLEM, ENTITY_CATEGORY_DIAGNOSTIC
import esphome.final_validate as fv
from esphome.types import ConfigType

from . import CONF_POWER_LIMIT_FEEDBACK, CONF_SUNSPEC_ID, DOMAIN, SunspecComponent

DEPENDENCIES = ["sunspec"]

CONF_LIMITING = "limiting"
CONF_LIMIT_MISMATCH = "limit_mismatch"

ICON_SPEEDOMETER_SLOW = "mdi:speedometer-slow"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_SUNSPEC_ID): cv.use_id(SunspecComponent),
        cv.Optional(CONF_LIMITING): binary_sensor.binary_sensor_schema(
            icon=ICON_SPEEDOMETER_SLOW,
        ),
        cv.Optional(CONF_LIMIT_MISMATCH): binary_sensor.binary_sensor_schema(
            device_class=DEVICE_CLASS_PROBLEM,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
    }
)


def _final_validate(config: ConfigType) -> None:
    if CONF_LIMIT_MISMATCH not in config:
        return
    hub = fv.get_declaring_config(config[CONF_SUNSPEC_ID])
    if CONF_POWER_LIMIT_FEEDBACK not in hub:
        raise cv.Invalid(
            f"{CONF_LIMIT_MISMATCH} needs the limit the inverter reports: set "
            f"{CONF_POWER_LIMIT_FEEDBACK} in {DOMAIN}",
            path=[CONF_LIMIT_MISMATCH],
        )


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config: ConfigType) -> None:
    hub = await cg.get_variable(config[CONF_SUNSPEC_ID])
    binary_sensors = binary_sensor.sub_binary_sensors(config)
    await binary_sensors(CONF_LIMITING, hub.set_limiting_binary_sensor)
    await binary_sensors(CONF_LIMIT_MISMATCH, hub.set_limit_mismatch_binary_sensor)

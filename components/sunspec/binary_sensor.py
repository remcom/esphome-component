import esphome.codegen as cg
from esphome.components import binary_sensor
import esphome.config_validation as cv
from esphome.types import ConfigType

from . import CONF_SUNSPEC_ID, SunspecComponent

DEPENDENCIES = ["sunspec"]

CONF_LIMITING = "limiting"

ICON_SPEEDOMETER_SLOW = "mdi:speedometer-slow"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_SUNSPEC_ID): cv.use_id(SunspecComponent),
        cv.Optional(CONF_LIMITING): binary_sensor.binary_sensor_schema(
            icon=ICON_SPEEDOMETER_SLOW,
        ),
    }
)


async def to_code(config: ConfigType) -> None:
    hub = await cg.get_variable(config[CONF_SUNSPEC_ID])
    binary_sensors = binary_sensor.sub_binary_sensors(config)
    await binary_sensors(CONF_LIMITING, hub.set_limiting_binary_sensor)

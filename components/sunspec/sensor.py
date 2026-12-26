import esphome.codegen as cg
from esphome.components import sensor
import esphome.config_validation as cv
from esphome.const import ENTITY_CATEGORY_DIAGNOSTIC
from esphome.types import ConfigType

from . import CONF_SUNSPEC_ID, SunspecComponent

DEPENDENCIES = ["sunspec"]

CONF_CONNECTED_CLIENTS = "connected_clients"
CONF_POWER_LIMIT = "power_limit"

ICON_LAN_CONNECT = "mdi:lan-connect"
ICON_TRANSMISSION_TOWER_EXPORT = "mdi:transmission-tower-export"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_SUNSPEC_ID): cv.use_id(SunspecComponent),
        cv.Optional(CONF_POWER_LIMIT): sensor.sensor_schema(
            kind=sensor.PERCENT,
            accuracy_decimals=2,
            icon=ICON_TRANSMISSION_TOWER_EXPORT,
        ),
        cv.Optional(CONF_CONNECTED_CLIENTS): sensor.sensor_schema(
            accuracy_decimals=0,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
            icon=ICON_LAN_CONNECT,
        ),
    }
)


async def to_code(config: ConfigType) -> None:
    hub = await cg.get_variable(config[CONF_SUNSPEC_ID])
    sensors = sensor.sub_sensors(config)
    await sensors(CONF_POWER_LIMIT, hub.set_power_limit_sensor)
    await sensors(CONF_CONNECTED_CLIENTS, hub.set_connected_clients_sensor)

import esphome.codegen as cg
from esphome.components import binary_sensor
import esphome.config_validation as cv
from esphome.const import DEVICE_CLASS_CONNECTIVITY, ENTITY_CATEGORY_DIAGNOSTIC
from esphome.types import ConfigType

from . import CONF_GRID_METER_ID, GridMeterComponent

DEPENDENCIES = ["grid_meter"]

CONF_CLIENT_CONNECTED = "client_connected"
CONF_DATA_VALID = "data_valid"

ICON_CHECK_NETWORK = "mdi:check-network"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_GRID_METER_ID): cv.use_id(GridMeterComponent),
        cv.Optional(CONF_CLIENT_CONNECTED): binary_sensor.binary_sensor_schema(
            device_class=DEVICE_CLASS_CONNECTIVITY,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
        cv.Optional(CONF_DATA_VALID): binary_sensor.binary_sensor_schema(
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
            icon=ICON_CHECK_NETWORK,
        ),
    }
)


async def to_code(config: ConfigType) -> None:
    hub = await cg.get_variable(config[CONF_GRID_METER_ID])
    binary_sensors = binary_sensor.sub_binary_sensors(config)
    await binary_sensors(CONF_CLIENT_CONNECTED, hub.set_client_connected_binary_sensor)
    await binary_sensors(CONF_DATA_VALID, hub.set_data_valid_binary_sensor)

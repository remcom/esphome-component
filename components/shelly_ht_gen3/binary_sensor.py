import esphome.codegen as cg
from esphome.components import binary_sensor
import esphome.config_validation as cv
from esphome.const import (
    DEVICE_CLASS_BATTERY,
    DEVICE_CLASS_PLUG,
    ENTITY_CATEGORY_DIAGNOSTIC,
)
from esphome.types import ConfigType

from . import CONF_SHELLY_HT_GEN3_ID, ShellyHTGen3, require_battery

DEPENDENCIES = ["shelly_ht_gen3"]

CONF_EXTERNAL_POWER = "external_power"
CONF_LOW_BATTERY = "low_battery"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_SHELLY_HT_GEN3_ID): cv.use_id(ShellyHTGen3),
        cv.Optional(CONF_EXTERNAL_POWER): binary_sensor.binary_sensor_schema(
            device_class=DEVICE_CLASS_PLUG,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
        cv.Optional(CONF_LOW_BATTERY): binary_sensor.binary_sensor_schema(
            device_class=DEVICE_CLASS_BATTERY,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
    }
)

FINAL_VALIDATE_SCHEMA = require_battery(CONF_EXTERNAL_POWER, CONF_LOW_BATTERY)


async def to_code(config: ConfigType) -> None:
    hub = await cg.get_variable(config[CONF_SHELLY_HT_GEN3_ID])
    binary_sensors = binary_sensor.sub_binary_sensors(config)
    await binary_sensors(CONF_EXTERNAL_POWER, hub.set_external_power_binary_sensor)
    await binary_sensors(CONF_LOW_BATTERY, hub.set_low_battery_binary_sensor)

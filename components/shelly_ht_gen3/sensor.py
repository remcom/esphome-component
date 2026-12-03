import esphome.codegen as cg
from esphome.components import sensor
import esphome.config_validation as cv
from esphome.const import (
    CONF_BATTERY_LEVEL,
    CONF_BATTERY_VOLTAGE,
    ENTITY_CATEGORY_DIAGNOSTIC,
)
from esphome.types import ConfigType

from . import CONF_SHELLY_HT_GEN3_ID, ShellyHTGen3, require_battery

DEPENDENCIES = ["shelly_ht_gen3"]

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_SHELLY_HT_GEN3_ID): cv.use_id(ShellyHTGen3),
        cv.Optional(CONF_BATTERY_VOLTAGE): sensor.sensor_schema(
            kind=sensor.VOLTAGE,
            accuracy_decimals=2,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
        cv.Optional(CONF_BATTERY_LEVEL): sensor.sensor_schema(kind=sensor.BATTERY),
    }
)

FINAL_VALIDATE_SCHEMA = require_battery(CONF_BATTERY_VOLTAGE, CONF_BATTERY_LEVEL)


async def to_code(config: ConfigType) -> None:
    hub = await cg.get_variable(config[CONF_SHELLY_HT_GEN3_ID])
    sensors = sensor.sub_sensors(config)
    await sensors(CONF_BATTERY_VOLTAGE, hub.set_battery_voltage_sensor)
    await sensors(CONF_BATTERY_LEVEL, hub.set_battery_level_sensor)

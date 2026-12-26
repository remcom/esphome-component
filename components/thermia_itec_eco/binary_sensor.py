import esphome.codegen as cg
from esphome.components import binary_sensor
import esphome.config_validation as cv
from esphome.const import (
    CONF_ID,
    DEVICE_CLASS_HEAT,
    DEVICE_CLASS_PROBLEM,
    DEVICE_CLASS_RUNNING,
    ENTITY_CATEGORY_DIAGNOSTIC,
)
from esphome.types import ConfigType

from . import (
    CONF_THERMIA_ITEC_ECO_ID,
    ThermiaItecEco,
    require_room_sensor,
    thermia_itec_eco_ns,
)

DEPENDENCIES = ["thermia_itec_eco"]

BinarySensorType = thermia_itec_eco_ns.enum("BinarySensorType")

CONF_MAX_STARTS = "max_starts"
CONF_ROOM_SENSOR_ACTIVE = "room_sensor_active"
CONF_SHORT_CYCLING = "short_cycling"
CONF_WINDOW = "window"

MAX_SHORT_CYCLING_STARTS = 20  # as in thermia_itec_eco.h

ICON_FAN = "mdi:fan"
ICON_HEAT_PUMP = "mdi:heat-pump"
ICON_PUMP = "mdi:pump"
ICON_SNOWFLAKE_MELT = "mdi:snowflake-melt"
ICON_THERMOSTAT = "mdi:thermostat"
ICON_VALVE = "mdi:valve"
ICON_WATER_BOILER = "mdi:water-boiler"
ICON_LIGHTNING_BOLT = "mdi:lightning-bolt"


def _running(icon: str) -> cv.Schema:
    return binary_sensor.binary_sensor_schema(
        device_class=DEVICE_CLASS_RUNNING, icon=icon
    )


# Config key -> (BinarySensorType enum value, schema)
BINARY_SENSORS: dict[str, tuple[str, cv.Schema]] = {
    "compressor": ("BINARY_SENSOR_TYPE_COMPRESSOR", _running(ICON_HEAT_PUMP)),
    "defrost": ("BINARY_SENSOR_TYPE_DEFROST", _running(ICON_SNOWFLAKE_MELT)),
    "outdoor_fan": ("BINARY_SENSOR_TYPE_OUTDOOR_FAN", _running(ICON_FAN)),
    "circulation_pump": ("BINARY_SENSOR_TYPE_CIRCULATION_PUMP", _running(ICON_PUMP)),
    "hot_water_valve": ("BINARY_SENSOR_TYPE_HOT_WATER_VALVE", _running(ICON_VALVE)),
    "immersion_heater_1": (
        "BINARY_SENSOR_TYPE_IMMERSION_HEATER_1",
        binary_sensor.binary_sensor_schema(device_class=DEVICE_CLASS_HEAT),
    ),
    "immersion_heater_2": (
        "BINARY_SENSOR_TYPE_IMMERSION_HEATER_2",
        binary_sensor.binary_sensor_schema(device_class=DEVICE_CLASS_HEAT),
    ),
    "external_aux_heater": (
        "BINARY_SENSOR_TYPE_EXTERNAL_AUX_HEATER",
        binary_sensor.binary_sensor_schema(device_class=DEVICE_CLASS_HEAT),
    ),
    "hot_water_top_up": (
        "BINARY_SENSOR_TYPE_HOT_WATER_TOP_UP",
        _running(ICON_WATER_BOILER),
    ),
    "high_power": (
        "BINARY_SENSOR_TYPE_HIGH_POWER",
        binary_sensor.binary_sensor_schema(icon=ICON_LIGHTNING_BOLT),
    ),
    CONF_ROOM_SENSOR_ACTIVE: (
        "BINARY_SENSOR_TYPE_ROOM_SENSOR_ACTIVE",
        binary_sensor.binary_sensor_schema(
            device_class=DEVICE_CLASS_RUNNING,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
            icon=ICON_THERMOSTAT,
        ),
    ),
    CONF_SHORT_CYCLING: (
        "BINARY_SENSOR_TYPE_SHORT_CYCLING",
        binary_sensor.binary_sensor_schema(
            device_class=DEVICE_CLASS_PROBLEM,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ).extend(
            {
                # On when the compressor starts more often than this within the window
                cv.Optional(CONF_MAX_STARTS, default=4): cv.int_range(
                    min=1, max=MAX_SHORT_CYCLING_STARTS
                ),
                cv.Optional(CONF_WINDOW, default="1h"): cv.All(
                    cv.positive_time_period_milliseconds,
                    cv.Range(min=cv.TimePeriod(seconds=1), max=cv.TimePeriod(hours=24)),
                ),
            }
        ),
    ),
}

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ID): cv.declare_id(cg.EntityBase),
        cv.GenerateID(CONF_THERMIA_ITEC_ECO_ID): cv.use_id(ThermiaItecEco),
        **{cv.Optional(key): schema for key, (_, schema) in BINARY_SENSORS.items()},
    }
)

FINAL_VALIDATE_SCHEMA = require_room_sensor(CONF_ROOM_SENSOR_ACTIVE)


async def to_code(config: ConfigType) -> None:
    hub = await cg.get_variable(config[CONF_THERMIA_ITEC_ECO_ID])
    for key, (sensor_type, _) in BINARY_SENSORS.items():
        if (sensor_config := config.get(key)) is not None:
            sens = await binary_sensor.new_binary_sensor(sensor_config)
            cg.add(hub.set_binary_sensor(getattr(BinarySensorType, sensor_type), sens))
    if (cycling := config.get(CONF_SHORT_CYCLING)) is not None:
        cg.add_define("USE_THERMIA_ITEC_ECO_SHORT_CYCLING")
        cg.add(
            hub.set_short_cycling(
                cycling[CONF_MAX_STARTS], cycling[CONF_WINDOW].total_milliseconds
            )
        )

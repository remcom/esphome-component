import esphome.codegen as cg
from esphome.components import sensor
import esphome.config_validation as cv
from esphome.const import (
    CONF_ID,
    CONF_POWER,
    CONF_TIME_ID,
    DEVICE_CLASS_PRESSURE,
    DEVICE_CLASS_VOLUME_FLOW_RATE,
    ENTITY_CATEGORY_DIAGNOSTIC,
    STATE_CLASS_MEASUREMENT,
    STATE_CLASS_TOTAL_INCREASING,
    UNIT_CELSIUS,
    UNIT_CUBIC_METER_PER_HOUR,
    UNIT_REVOLUTIONS_PER_MINUTE,
)
import esphome.final_validate as fv
from esphome.types import ConfigType

from . import (
    CONF_HEAT_ESTIMATE,
    CONF_THERMIA_ITEC_ECO_ID,
    DOMAIN,
    ThermiaItecEco,
    thermia_itec_eco_ns,
)

DEPENDENCIES = ["thermia_itec_eco"]

CONF_COP = "cop"
CONF_COP_DAY = "cop_day"
CONF_COP_SEASON = "cop_season"
CONF_HEAT_ENERGY = "heat_energy"
CONF_HEAT_OUTPUT = "heat_output"
CONF_WATER_FLOW = "water_flow"

SensorType = thermia_itec_eco_ns.enum("SensorType")

UNIT_BAR = "bar"
UNIT_KELVIN = "K"
UNIT_STEPS = "steps"

ICON_COUNTER = "mdi:counter"
ICON_FAN = "mdi:fan"
ICON_HEAT_PUMP = "mdi:heat-pump"
ICON_PUMP = "mdi:pump"
ICON_SNOWFLAKE_MELT = "mdi:snowflake-melt"
ICON_THERMOSTAT = "mdi:thermostat"
ICON_VALVE = "mdi:valve"


def _temperature(decimals: int = 0, **kwargs) -> cv.Schema:
    return sensor.sensor_schema(
        kind=sensor.TEMPERATURE, accuracy_decimals=decimals, **kwargs
    )


def _setting(unit: str | None = None, **kwargs) -> cv.Schema:
    """A setting published by the display (read-only here)."""
    if unit is not None:
        kwargs["unit_of_measurement"] = unit
    return sensor.sensor_schema(
        accuracy_decimals=0,
        entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        icon=ICON_THERMOSTAT,
        **kwargs,
    )


def _period_cop() -> cv.Schema:
    return sensor.sensor_schema(
        state_class=STATE_CLASS_MEASUREMENT, accuracy_decimals=2, icon=ICON_HEAT_PUMP
    )


# Config key -> (SensorType enum value, schema)
SENSORS: dict[str, tuple[str, cv.Schema]] = {
    "supply_temperature": ("SENSOR_TYPE_SUPPLY_TEMPERATURE", _temperature()),
    "outdoor_temperature": ("SENSOR_TYPE_OUTDOOR_TEMPERATURE", _temperature()),
    "hot_water_top_temperature": (
        "SENSOR_TYPE_HOT_WATER_TOP_TEMPERATURE",
        _temperature(),
    ),
    "hot_water_temperature": ("SENSOR_TYPE_HOT_WATER_TEMPERATURE", _temperature()),
    "room_temperature": ("SENSOR_TYPE_ROOM_TEMPERATURE", _temperature(1)),
    "room_setpoint": (
        "SENSOR_TYPE_ROOM_SETPOINT",
        _temperature(icon=ICON_THERMOSTAT),
    ),
    "target_supply_temperature": (
        "SENSOR_TYPE_TARGET_SUPPLY_TEMPERATURE",
        _temperature(1),
    ),
    "condenser_inlet_temperature": (
        "SENSOR_TYPE_CONDENSER_INLET_TEMPERATURE",
        _temperature(1),
    ),
    "condenser_outlet_temperature": (
        "SENSOR_TYPE_CONDENSER_OUTLET_TEMPERATURE",
        _temperature(1),
    ),
    # Outdoor unit refrigerant circuit, unconfirmed on the Eco (see thermia_itec_eco.cpp).
    "liquid_line_temperature": (
        "SENSOR_TYPE_LIQUID_LINE_TEMPERATURE",
        _temperature(1, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    ),
    "discharge_gas_temperature": (
        "SENSOR_TYPE_DISCHARGE_GAS_TEMPERATURE",
        _temperature(1, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    ),
    "evaporator_temperature": (
        "SENSOR_TYPE_EVAPORATOR_TEMPERATURE",
        _temperature(1, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    ),
    "outdoor_unit_air_temperature": (
        "SENSOR_TYPE_OUTDOOR_UNIT_AIR_TEMPERATURE",
        _temperature(1),
    ),
    "compressor_temperature": (
        "SENSOR_TYPE_COMPRESSOR_TEMPERATURE",
        _temperature(1, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    ),
    "outdoor_unit_target_temperature": (
        "SENSOR_TYPE_OUTDOOR_UNIT_TARGET_TEMPERATURE",
        _temperature(1, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    ),
    "high_pressure": (
        "SENSOR_TYPE_HIGH_PRESSURE",
        sensor.sensor_schema(
            device_class=DEVICE_CLASS_PRESSURE,
            unit_of_measurement=UNIT_BAR,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=1,
        ),
    ),
    "compressor_frequency": (
        "SENSOR_TYPE_COMPRESSOR_FREQUENCY",
        sensor.sensor_schema(
            kind=sensor.FREQUENCY, accuracy_decimals=0, icon=ICON_HEAT_PUMP
        ),
    ),
    "compressor_current": (
        "SENSOR_TYPE_COMPRESSOR_CURRENT",
        sensor.sensor_schema(kind=sensor.CURRENT, accuracy_decimals=1),
    ),
    "outdoor_fan_speed": (
        "SENSOR_TYPE_OUTDOOR_FAN_SPEED",
        sensor.sensor_schema(
            unit_of_measurement=UNIT_REVOLUTIONS_PER_MINUTE,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=0,
            icon=ICON_FAN,
        ),
    ),
    "expansion_valve_position": (
        "SENSOR_TYPE_EXPANSION_VALVE_POSITION",
        sensor.sensor_schema(
            unit_of_measurement=UNIT_STEPS,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=0,
            icon=ICON_VALVE,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
    ),
    "circulation_pump_speed": (
        "SENSOR_TYPE_CIRCULATION_PUMP_SPEED",
        sensor.sensor_schema(kind=sensor.PERCENT, icon=ICON_PUMP),
    ),
    "heating_curve": ("SENSOR_TYPE_HEATING_CURVE", _setting()),
    "heating_curve_min": ("SENSOR_TYPE_HEATING_CURVE_MIN", _setting(UNIT_CELSIUS)),
    "heating_curve_max": ("SENSOR_TYPE_HEATING_CURVE_MAX", _setting(UNIT_CELSIUS)),
    "curve_correction_plus_5": (
        "SENSOR_TYPE_CURVE_CORRECTION_PLUS_5",
        _setting(UNIT_KELVIN),
    ),
    "curve_correction_0": ("SENSOR_TYPE_CURVE_CORRECTION_0", _setting(UNIT_KELVIN)),
    "curve_correction_minus_5": (
        "SENSOR_TYPE_CURVE_CORRECTION_MINUS_5",
        _setting(UNIT_KELVIN),
    ),
    "heating_stop_temperature": (
        "SENSOR_TYPE_HEATING_STOP_TEMPERATURE",
        _setting(UNIT_CELSIUS),
    ),
    "setback_temperature": (
        "SENSOR_TYPE_SETBACK_TEMPERATURE",
        _setting(UNIT_CELSIUS),
    ),
    "room_factor": ("SENSOR_TYPE_ROOM_FACTOR", _setting()),
    # Estimates; need the hub's heat_estimate block
    CONF_WATER_FLOW: (
        "SENSOR_TYPE_WATER_FLOW",
        sensor.sensor_schema(
            unit_of_measurement=UNIT_CUBIC_METER_PER_HOUR,
            device_class=DEVICE_CLASS_VOLUME_FLOW_RATE,
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=2,
        ),
    ),
    CONF_HEAT_OUTPUT: (
        "SENSOR_TYPE_HEAT_OUTPUT",
        sensor.sensor_schema(kind=sensor.POWER, accuracy_decimals=0),
    ),
    CONF_COP: (
        "SENSOR_TYPE_COP",
        sensor.sensor_schema(
            state_class=STATE_CLASS_MEASUREMENT,
            accuracy_decimals=1,
            icon=ICON_HEAT_PUMP,
        ),
    ),
    # Counted by the component and stored in flash
    "compressor_run_time": (
        "SENSOR_TYPE_COMPRESSOR_RUN_TIME",
        sensor.sensor_schema(
            kind=sensor.DURATION_H,
            state_class=STATE_CLASS_TOTAL_INCREASING,
            accuracy_decimals=1,
        ),
    ),
    "compressor_starts": (
        "SENSOR_TYPE_COMPRESSOR_STARTS",
        sensor.sensor_schema(
            state_class=STATE_CLASS_TOTAL_INCREASING,
            accuracy_decimals=0,
            icon=ICON_COUNTER,
        ),
    ),
    "defrost_count": (
        "SENSOR_TYPE_DEFROST_COUNT",
        sensor.sensor_schema(
            state_class=STATE_CLASS_TOTAL_INCREASING,
            accuracy_decimals=0,
            icon=ICON_SNOWFLAKE_MELT,
        ),
    ),
    CONF_HEAT_ENERGY: (
        "SENSOR_TYPE_HEAT_ENERGY",
        sensor.sensor_schema(
            kind=sensor.ENERGY_KWH, accuracy_decimals=1, icon=ICON_HEAT_PUMP
        ),
    ),
    CONF_COP_DAY: ("SENSOR_TYPE_COP_DAY", _period_cop()),
    CONF_COP_SEASON: ("SENSOR_TYPE_COP_SEASON", _period_cop()),
}

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_ID): cv.declare_id(cg.EntityBase),
        cv.GenerateID(CONF_THERMIA_ITEC_ECO_ID): cv.use_id(ThermiaItecEco),
        **{cv.Optional(key): schema for key, (_, schema) in SENSORS.items()},
    }
)


# Sensors that need the heat_estimate block -> the options they need in it
ESTIMATES = {
    CONF_WATER_FLOW: (),
    CONF_HEAT_OUTPUT: (),
    CONF_HEAT_ENERGY: (),
    CONF_COP: (CONF_POWER,),
    CONF_COP_DAY: (CONF_POWER, CONF_TIME_ID),
    CONF_COP_SEASON: (CONF_POWER, CONF_TIME_ID),
}
NEEDS = {
    CONF_POWER: "the heat pump's electrical power",
    CONF_TIME_ID: "the time",
}


def _final_validate(config: ConfigType) -> None:
    for key, needs in ESTIMATES.items():
        if key not in config:
            continue
        hub = fv.get_declaring_config(config[CONF_THERMIA_ITEC_ECO_ID])
        if (estimate := hub.get(CONF_HEAT_ESTIMATE)) is None:
            raise cv.Invalid(
                f"{key} needs a {CONF_HEAT_ESTIMATE} block in {DOMAIN}", path=[key]
            )
        for option in needs:
            if option not in estimate:
                raise cv.Invalid(
                    f"{key} needs {NEEDS[option]}: set {option} in the "
                    f"{CONF_HEAT_ESTIMATE} block of {DOMAIN}",
                    path=[key],
                )


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config: ConfigType) -> None:
    hub = await cg.get_variable(config[CONF_THERMIA_ITEC_ECO_ID])
    for key, (sensor_type, _) in SENSORS.items():
        if (sensor_config := config.get(key)) is not None:
            sens = await sensor.new_sensor(sensor_config)
            cg.add(hub.set_sensor(getattr(SensorType, sensor_type), sens))

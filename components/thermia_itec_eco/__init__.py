import esphome.codegen as cg
from esphome.components import sensor, uart
import esphome.config_validation as cv
from esphome.const import (
    CONF_ID,
    CONF_PLATFORM,
    CONF_POWER,
    CONF_SENSOR,
    CONF_TEMPERATURE,
    CONF_TIMEOUT,
    CONF_UPDATE_INTERVAL,
)
from esphome.core import CORE, ID
import esphome.final_validate as fv
from esphome.types import ConfigType

CODEOWNERS = ["@remcom"]
DEPENDENCIES = ["uart"]
DOMAIN = "thermia_itec_eco"

thermia_itec_eco_ns = cg.esphome_ns.namespace("thermia_itec_eco")
ThermiaItecEco = thermia_itec_eco_ns.class_(
    "ThermiaItecEco", cg.Component, uart.UARTDevice
)

CONF_THERMIA_ITEC_ECO_ID = "thermia_itec_eco_id"
CONF_BUS_TIMEOUT = "bus_timeout"
CONF_FLOW_PER_PUMP_PERCENT = "flow_per_pump_percent"
CONF_HEAT_ESTIMATE = "heat_estimate"
CONF_ROOM_SENSOR = "room_sensor"

# The display panel is the bus master: Modbus RTU at 9600 baud, 8E1.
BUS_BAUD_RATE = 9600

ROOM_SENSOR_SCHEMA = cv.Schema(
    {
        cv.Required(CONF_TEMPERATURE): cv.use_id(sensor.Sensor),
        cv.Optional(CONF_TIMEOUT, default="1h"): cv.positive_time_period_milliseconds,
    }
)

HEAT_ESTIMATE_SCHEMA = cv.Schema(
    {
        # m³/h of water per % of circulation pump speed; the heat pump does not measure flow
        cv.Required(CONF_FLOW_PER_PUMP_PERCENT): cv.float_range(
            min=0, max=1, min_included=False
        ),
        # Electrical power of the heat pump in W, for the COP
        cv.Optional(CONF_POWER): cv.use_id(sensor.Sensor),
        cv.Optional(CONF_UPDATE_INTERVAL, default="60s"): cv.All(
            cv.positive_time_period_milliseconds,
            cv.Range(min=cv.TimePeriod(seconds=1)),
        ),
    }
)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(ThermiaItecEco),
            cv.Optional(
                CONF_BUS_TIMEOUT, default="30s"
            ): cv.positive_time_period_milliseconds,
            cv.Optional(CONF_ROOM_SENSOR): ROOM_SENSOR_SCHEMA,
            cv.Optional(CONF_HEAT_ESTIMATE): HEAT_ESTIMATE_SCHEMA,
        }
    )
    .extend(uart.UART_DEVICE_SCHEMA)
    .extend(cv.COMPONENT_SCHEMA),
    cv.require_esphome_version(2026, 12, 0),
)


def _final_validate(config: ConfigType) -> None:
    uart.final_validate_device_schema(
        DOMAIN,
        baud_rate=BUS_BAUD_RATE,
        require_rx=True,
        # Only the room sensor emulation transmits; without it the component only listens.
        require_tx=CONF_ROOM_SENSOR in config,
        data_bits=8,
        parity="EVEN",
        stop_bits=1,
    )(config)


FINAL_VALIDATE_SCHEMA = _final_validate


def require_room_sensor(*keys: str):
    """Platform final validator: `keys` only work when the hub emulates the room sensor."""

    def validator(config: ConfigType) -> None:
        if not any(key in config for key in keys):
            return
        if CONF_ROOM_SENSOR not in fv.get_declaring_config(
            config[CONF_THERMIA_ITEC_ECO_ID]
        ):
            key = next(key for key in keys if key in config)
            raise cv.Invalid(
                f"{key} needs room sensor emulation: add a {CONF_ROOM_SENSOR} block "
                f"to {DOMAIN}",
                path=[key],
            )

    return validator


def _is_homeassistant_sensor(sensor_id: ID) -> bool:
    return any(
        conf[CONF_ID] == sensor_id and conf[CONF_PLATFORM] == "homeassistant"
        for conf in CORE.config.get(CONF_SENSOR, [])
        if CONF_ID in conf
    )


async def to_code(config: ConfigType) -> None:
    var = await uart.new_uart_component(config)

    cg.add(var.set_bus_timeout(config[CONF_BUS_TIMEOUT].total_milliseconds))
    if (room_config := config.get(CONF_ROOM_SENSOR)) is not None:
        cg.add_define("USE_THERMIA_ITEC_ECO_ROOM_SENSOR")
        temperature = await cg.get_variable(room_config[CONF_TEMPERATURE])
        cg.add(
            var.set_room_sensor(
                temperature, room_config[CONF_TIMEOUT].total_milliseconds
            )
        )
        if _is_homeassistant_sensor(room_config[CONF_TEMPERATURE]):
            # The timeout then runs only while Home Assistant is disconnected
            cg.add_define("USE_THERMIA_ITEC_ECO_API_INPUT")
    if (heat_config := config.get(CONF_HEAT_ESTIMATE)) is not None:
        cg.add_define("USE_THERMIA_ITEC_ECO_HEAT_ESTIMATE")
        cg.add(
            var.set_heat_estimate(
                heat_config[CONF_FLOW_PER_PUMP_PERCENT],
                heat_config[CONF_UPDATE_INTERVAL].total_milliseconds,
            )
        )
        await cg.add_variable(var.set_power_input, heat_config.get(CONF_POWER))

from esphome import automation
import esphome.codegen as cg
from esphome.components import binary_sensor, modbus_controller, number, sensor, socket
from esphome.components.const import CONF_ALLOWED_IPS
import esphome.config_validation as cv
from esphome.const import (
    CONF_ADDRESS,
    CONF_APPARENT_POWER,
    CONF_CURRENT,
    CONF_ENERGY,
    CONF_ID,
    CONF_MAX_CONNECTIONS,
    CONF_MAX_VALUE,
    CONF_MIN_VALUE,
    CONF_MODEL,
    CONF_NAME,
    CONF_PORT,
    CONF_POWER,
    CONF_POWER_FACTOR,
    CONF_REACTIVE_POWER,
    CONF_TEMPERATURE,
    CONF_VERSION,
    CONF_VOLTAGE,
)
from esphome.core import CORE
import esphome.final_validate as fv
from esphome.types import ConfigType

AUTO_LOAD = ["sensor", "socket"]
CODEOWNERS = ["@remcom"]
DEPENDENCIES = ["network"]
DOMAIN = "sunspec"
MULTI_CONF = True

sunspec_ns = cg.esphome_ns.namespace("sunspec")
SunspecComponent = sunspec_ns.class_("SunspecComponent", cg.Component)
StringValue = sunspec_ns.enum("StringValue")

CONF_MANUFACTURER = "manufacturer"
CONF_SERIAL_NUMBER = "serial_number"
CONF_RATED_POWER = "rated_power"
CONF_STALE_TIMEOUT = "stale_timeout"
CONF_PHASES = "phases"
CONF_AC_POWER = "ac_power"
CONF_AC_VOLTAGE = "ac_voltage"
CONF_AC_CURRENT = "ac_current"
CONF_AC_CURRENT_PHASE_A = "ac_current_phase_a"
CONF_AC_CURRENT_PHASE_B = "ac_current_phase_b"
CONF_AC_CURRENT_PHASE_C = "ac_current_phase_c"
CONF_AC_VOLTAGE_PHASE_B = "ac_voltage_phase_b"
CONF_AC_VOLTAGE_PHASE_C = "ac_voltage_phase_c"
CONF_AC_FREQUENCY = "ac_frequency"
CONF_ENERGY_TOTAL = "energy_total"
CONF_DC_POWER = "dc_power"
CONF_DC_VOLTAGE = "dc_voltage"
CONF_DC_CURRENT = "dc_current"
CONF_MODBUS_CONTROLLER_ID = "modbus_controller_id"
CONF_POWER_LIMIT_REGISTER = "power_limit_register"
CONF_POWER_LIMIT_MULTIPLY = "power_limit_multiply"
CONF_POWER_LIMIT_NUMBER_ID = "power_limit_number_id"
CONF_ON_POWER_LIMIT = "on_power_limit"
CONF_DEFAULT_REVERT_TIMEOUT = "default_revert_timeout"
CONF_FAULT = "fault"
CONF_POWER_LIMIT_FEEDBACK = "power_limit_feedback"
CONF_POWER_LIMIT_FEEDBACK_DELAY = "power_limit_feedback_delay"
CONF_STRINGS = "strings"
CONF_RESTORE_FULL_POWER_AFTER = "restore_full_power_after"
CONF_SUNSPEC_ID = "sunspec_id"

# Largest rated power that still fits the 16-bit power registers at the maximum scale factor
MAX_RATED_POWER = 2_000_000

# Values sent to power_limit_number_id: 0-100 = limit in %, 110 = limit disabled
POWER_LIMIT_NUMBER_MIN = 0
POWER_LIMIT_NUMBER_DISABLED = 110

# Strings (MPPT inputs) in Model 160
MAX_STRINGS = 8
STRING_VALUES = {
    CONF_POWER: StringValue.STRING_VALUE_POWER,
    CONF_VOLTAGE: StringValue.STRING_VALUE_VOLTAGE,
    CONF_CURRENT: StringValue.STRING_VALUE_CURRENT,
    CONF_ENERGY: StringValue.STRING_VALUE_ENERGY,
    CONF_TEMPERATURE: StringValue.STRING_VALUE_TEMPERATURE,
}

PHASE_SENSOR_KEYS = [
    CONF_AC_CURRENT_PHASE_A,
    CONF_AC_CURRENT_PHASE_B,
    CONF_AC_CURRENT_PHASE_C,
    CONF_AC_VOLTAGE_PHASE_B,
    CONF_AC_VOLTAGE_PHASE_C,
]


def ascii_string(value: object) -> str:
    """Validate a string that is packed byte-wise into SunSpec registers."""
    value = cv.string_strict(value)
    if not value.isascii():
        raise cv.Invalid("must contain only ASCII characters")
    return value


def power_scale_factor(rated_power: int) -> int:
    """Smallest scale factor keeping 1.5x rated power (DC oversizing) within int16."""
    for sf in range(3):
        if rated_power * 1.5 / 10**sf <= 32767:
            return sf
    raise ValueError(f"rated_power {rated_power} exceeds {MAX_RATED_POWER}")


def _validate_phases(config: ConfigType) -> ConfigType:
    if config[CONF_PHASES] == 1:
        for key in PHASE_SENSOR_KEYS:
            if key in config:
                raise cv.Invalid(f"'{key}' requires 'phases: 3'")
    return config


def _validate_write_back(config: ConfigType) -> ConfigType:
    if CONF_POWER_LIMIT_MULTIPLY in config and CONF_POWER_LIMIT_REGISTER not in config:
        raise cv.Invalid(
            f"'{CONF_POWER_LIMIT_MULTIPLY}' requires '{CONF_POWER_LIMIT_REGISTER}'",
            path=[CONF_POWER_LIMIT_MULTIPLY],
        )
    if (
        CONF_POWER_LIMIT_FEEDBACK_DELAY in config
        and CONF_POWER_LIMIT_FEEDBACK not in config
    ):
        raise cv.Invalid(
            f"'{CONF_POWER_LIMIT_FEEDBACK_DELAY}' requires '{CONF_POWER_LIMIT_FEEDBACK}'",
            path=[CONF_POWER_LIMIT_FEEDBACK_DELAY],
        )
    has_write_back = any(
        key in config
        for key in (
            CONF_MODBUS_CONTROLLER_ID,
            CONF_POWER_LIMIT_NUMBER_ID,
            CONF_ON_POWER_LIMIT,
        )
    )
    for key in (CONF_RESTORE_FULL_POWER_AFTER, CONF_POWER_LIMIT_FEEDBACK):
        if key in config and not has_write_back:
            raise cv.Invalid(
                f"'{key}' requires a power limit write-back or '{CONF_ON_POWER_LIMIT}'",
                path=[key],
            )
    return config


STRING_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.Optional(CONF_NAME, default=""): cv.All(ascii_string, cv.Length(max=16)),
            **{cv.Optional(key): cv.use_id(sensor.Sensor) for key in STRING_VALUES},
        }
    ),
    # The power is worked out from the other two when it has no sensor
    cv.has_at_least_one_key(CONF_POWER, CONF_VOLTAGE, CONF_CURRENT),
)


def _consume_sockets(config: ConfigType) -> ConfigType:
    """Register the server's sockets, so the platform sizes the lwIP pools for them."""
    socket.consume_sockets(config[CONF_MAX_CONNECTIONS], DOMAIN)(config)
    socket.consume_sockets(1, DOMAIN, socket.SocketType.TCP_LISTEN)(config)
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(SunspecComponent),
            cv.Optional(CONF_PORT, default=502): cv.port,
            cv.Optional(CONF_MAX_CONNECTIONS, default=4): cv.int_range(min=1, max=8),
            cv.Optional(CONF_ADDRESS, default=1): cv.int_range(min=1, max=247),
            cv.Optional(CONF_ALLOWED_IPS): socket.IPV4_ALLOW_SCHEMA,
            # After this long without a sensor update, its registers report
            # "not implemented" and the inverter state falls back to Off (0 disables)
            cv.Optional(
                CONF_STALE_TIMEOUT, default="5min"
            ): cv.positive_time_period_milliseconds,
            # SunSpec strings are packed into fixed register counts — enforce max lengths
            cv.Required(CONF_MANUFACTURER): cv.All(ascii_string, cv.Length(max=32)),
            cv.Required(CONF_MODEL): cv.All(ascii_string, cv.Length(max=32)),
            cv.Optional(CONF_SERIAL_NUMBER, default=""): cv.All(
                ascii_string, cv.Length(max=32)
            ),
            cv.Optional(CONF_VERSION, default="1.0"): cv.All(
                ascii_string, cv.Length(max=16)
            ),
            cv.Required(CONF_RATED_POWER): cv.int_range(min=1, max=MAX_RATED_POWER),
            cv.Optional(CONF_PHASES, default=1): cv.one_of(1, 3, int=True),
            cv.Required(CONF_AC_POWER): cv.use_id(sensor.Sensor),
            # For phases: 3, ac_voltage is the phase A voltage
            cv.Required(CONF_AC_VOLTAGE): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_AC_CURRENT): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_AC_CURRENT_PHASE_A): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_AC_CURRENT_PHASE_B): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_AC_CURRENT_PHASE_C): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_AC_VOLTAGE_PHASE_B): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_AC_VOLTAGE_PHASE_C): cv.use_id(sensor.Sensor),
            cv.Required(CONF_AC_FREQUENCY): cv.use_id(sensor.Sensor),
            cv.Required(CONF_TEMPERATURE): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_ENERGY_TOTAL): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_DC_POWER): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_DC_VOLTAGE): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_DC_CURRENT): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_APPARENT_POWER): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_REACTIVE_POWER): cv.use_id(sensor.Sensor),
            # -1 to 1
            cv.Optional(CONF_POWER_FACTOR): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_FAULT): cv.use_id(binary_sensor.BinarySensor),
            cv.Optional(CONF_STRINGS): cv.All(
                cv.ensure_list(STRING_SCHEMA), cv.Length(min=1, max=MAX_STRINGS)
            ),
            cv.Inclusive(CONF_MODBUS_CONTROLLER_ID, "modbus_write_back"): cv.use_id(
                modbus_controller.ModbusController
            ),
            cv.Inclusive(
                CONF_POWER_LIMIT_REGISTER, "modbus_write_back"
            ): cv.hex_uint16_t,
            # Register units per percent, e.g. 100 for a register in 0.01 % (default 1)
            cv.Optional(CONF_POWER_LIMIT_MULTIPLY): cv.int_range(min=1, max=655),
            cv.Optional(CONF_POWER_LIMIT_NUMBER_ID): cv.use_id(number.Number),
            # Revert timeout for clients that never write WMaxLimPct_RvrtTms (0 = none)
            cv.Optional(CONF_DEFAULT_REVERT_TIMEOUT, default="0s"): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(max=cv.TimePeriod(days=1)),
            ),
            cv.Optional(CONF_RESTORE_FULL_POWER_AFTER): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(max=cv.TimePeriod(days=1)),
            ),
            # The limit the inverter reports, in percent
            cv.Optional(CONF_POWER_LIMIT_FEEDBACK): cv.use_id(sensor.Sensor),
            # Time for the inverter to take a limit over and for the sensor to update (default 60s)
            cv.Optional(
                CONF_POWER_LIMIT_FEEDBACK_DELAY
            ): cv.positive_time_period_milliseconds,
            cv.Optional(CONF_ON_POWER_LIMIT): automation.validate_automation({}),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.has_at_most_one_key(CONF_POWER_LIMIT_NUMBER_ID, CONF_MODBUS_CONTROLLER_ID),
    _validate_phases,
    _validate_write_back,
    _consume_sockets,
    cv.require_esphome_version(2026, 12, 0),
)


def _final_validate(config: ConfigType) -> None:
    full = fv.full_config.get()
    ports = [conf[CONF_PORT] for conf in full.get(DOMAIN, [])]
    if ports.count(config[CONF_PORT]) > 1:
        raise cv.Invalid(
            f"Multiple sunspec servers are configured on port {config[CONF_PORT]}; "
            "each server needs a unique port"
        )
    # grid_meter (same repository) also runs a Modbus TCP server, by default on port 502
    if (grid_meter := full.get("grid_meter")) is not None and grid_meter.get(
        CONF_PORT
    ) == config[CONF_PORT]:
        raise cv.Invalid(
            f"sunspec and grid_meter are both configured on port {config[CONF_PORT]}; "
            "give one of them a different port"
        )
    if (number_id := config.get(CONF_POWER_LIMIT_NUMBER_ID)) is not None:
        _validate_power_limit_number(fv.get_declaring_config(number_id))


def _validate_power_limit_number(number_config: ConfigType) -> None:
    """The number must accept 0 (0 % limit) and 110 (limit disabled).

    A number call outside min_value/max_value is dropped with only a warning, so a
    number with max_value: 100 would never leave curtailment.
    """
    if (
        max_value := number_config.get(CONF_MAX_VALUE)
    ) is not None and max_value < POWER_LIMIT_NUMBER_DISABLED:
        raise cv.Invalid(
            f"{CONF_POWER_LIMIT_NUMBER_ID} needs {CONF_MAX_VALUE} of at least "
            f"{POWER_LIMIT_NUMBER_DISABLED} (sent to disable the limit), got {max_value}",
            path=[CONF_POWER_LIMIT_NUMBER_ID],
        )
    if (
        min_value := number_config.get(CONF_MIN_VALUE)
    ) is not None and min_value > POWER_LIMIT_NUMBER_MIN:
        raise cv.Invalid(
            f"{CONF_POWER_LIMIT_NUMBER_ID} needs {CONF_MIN_VALUE} of at most "
            f"{POWER_LIMIT_NUMBER_MIN} (a 0 % limit), got {min_value}",
            path=[CONF_POWER_LIMIT_NUMBER_ID],
        )


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config: ConfigType) -> None:
    rated_power = config[CONF_RATED_POWER]
    var = cg.new_Pvariable(
        config[CONF_ID],
        config[CONF_MANUFACTURER],
        config[CONF_MODEL],
        rated_power,
        power_scale_factor(rated_power),
        await cg.get_variable(config[CONF_AC_POWER]),
        await cg.get_variable(config[CONF_AC_VOLTAGE]),
        await cg.get_variable(config[CONF_AC_FREQUENCY]),
        await cg.get_variable(config[CONF_TEMPERATURE]),
    )
    await cg.register_component(var, config)

    cg.add(var.set_port(config[CONF_PORT]))
    cg.add(var.set_max_connections(config[CONF_MAX_CONNECTIONS]))
    cg.add(var.set_unit_address(config[CONF_ADDRESS]))
    cg.add(var.set_stale_timeout(config[CONF_STALE_TIMEOUT].total_milliseconds))
    if config[CONF_PHASES] == 3:
        cg.add(var.set_model_id(103))
    cg.add(var.set_serial_number(config[CONF_SERIAL_NUMBER]))
    cg.add(var.set_version(config[CONF_VERSION]))

    for conf_key, setter in (
        (CONF_AC_CURRENT, var.set_ac_current),
        (CONF_AC_CURRENT_PHASE_A, var.set_ac_current_phase_a),
        (CONF_AC_CURRENT_PHASE_B, var.set_ac_current_phase_b),
        (CONF_AC_CURRENT_PHASE_C, var.set_ac_current_phase_c),
        (CONF_AC_VOLTAGE_PHASE_B, var.set_ac_voltage_phase_b),
        (CONF_AC_VOLTAGE_PHASE_C, var.set_ac_voltage_phase_c),
        (CONF_ENERGY_TOTAL, var.set_energy_total),
        (CONF_DC_POWER, var.set_dc_power),
        (CONF_DC_VOLTAGE, var.set_dc_voltage),
        (CONF_DC_CURRENT, var.set_dc_current),
        (CONF_APPARENT_POWER, var.set_apparent_power),
        (CONF_REACTIVE_POWER, var.set_reactive_power),
        (CONF_POWER_FACTOR, var.set_power_factor),
    ):
        await cg.add_variable(setter, config.get(conf_key))
    if (fault_id := config.get(CONF_FAULT)) is not None:
        cg.add_define("USE_SUNSPEC_FAULT")
        await cg.add_variable(var.set_fault, fault_id)

    if strings := config.get(CONF_STRINGS):
        # Sizes the register bank of every instance
        largest = max(len(conf.get(CONF_STRINGS, [])) for conf in CORE.config[DOMAIN])
        cg.add_define("USE_SUNSPEC_STRINGS", largest)
        for index, string in enumerate(strings):
            cg.add(var.add_string(string[CONF_NAME] or f"String {index + 1}"))
            for key, value in STRING_VALUES.items():
                if (sensor_id := string.get(key)) is not None:
                    sens = await cg.get_variable(sensor_id)
                    cg.add(var.set_string_sensor(index, value, sens))

    if (feedback_id := config.get(CONF_POWER_LIMIT_FEEDBACK)) is not None:
        cg.add_define("USE_SUNSPEC_LIMIT_FEEDBACK")
        delay = config.get(CONF_POWER_LIMIT_FEEDBACK_DELAY, cv.TimePeriod(seconds=60))
        cg.add(
            var.set_limit_feedback(
                await cg.get_variable(feedback_id), delay.total_milliseconds
            )
        )

    cg.add(var.set_default_revert_timeout(config[CONF_DEFAULT_REVERT_TIMEOUT]))
    cg.add_optional(
        var.set_restore_full_power_after, config.get(CONF_RESTORE_FULL_POWER_AFTER)
    )

    # Write-back code is compiled in only when configured, so configs without
    # modbus_controller / number don't need those components
    if (ctrl_id := config.get(CONF_MODBUS_CONTROLLER_ID)) is not None:
        cg.add_define("USE_SUNSPEC_MODBUS_CONTROLLER")
        ctrl = await cg.get_variable(ctrl_id)
        cg.add(
            var.set_modbus_controller(
                ctrl,
                config[CONF_POWER_LIMIT_REGISTER],
                config.get(CONF_POWER_LIMIT_MULTIPLY, 1),
            )
        )

    if (number_id := config.get(CONF_POWER_LIMIT_NUMBER_ID)) is not None:
        cg.add_define("USE_SUNSPEC_POWER_LIMIT_NUMBER")
        await cg.add_variable(var.set_power_limit_number, number_id)

    socket.add_ipv4_allow(var.set_allow, config.get(CONF_ALLOWED_IPS), config[CONF_ID])

    for conf in config.get(CONF_ON_POWER_LIMIT, []):
        await automation.build_callback_automation(
            var,
            "add_on_power_limit_callback",
            [(cg.float_, "level"), (cg.bool_, "enabled")],
            conf,
        )

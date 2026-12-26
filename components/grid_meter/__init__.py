import esphome.codegen as cg
from esphome.components import sensor, socket
from esphome.components.const import CONF_ALLOWED_IPS
import esphome.config_validation as cv
from esphome.const import CONF_CURRENT, CONF_FREQUENCY, CONF_ID, CONF_PORT, CONF_VOLTAGE
from esphome.types import ConfigType

AUTO_LOAD = ["sensor", "socket"]
CODEOWNERS = ["@remcom"]
DEPENDENCIES = ["network"]
DOMAIN = "grid_meter"

grid_meter_ns = cg.esphome_ns.namespace("grid_meter")
GridMeterComponent = grid_meter_ns.class_("GridMeterComponent", cg.Component)

CONF_POWER_IMPORT = "power_import"
CONF_POWER_EXPORT = "power_export"
CONF_ENERGY_IMP_T1 = "energy_import_t1"
CONF_ENERGY_IMP_T2 = "energy_import_t2"
CONF_ENERGY_EXP_T1 = "energy_export_t1"
CONF_ENERGY_EXP_T2 = "energy_export_t2"
CONF_SERIAL_NUMBER = "serial_number"
CONF_DATA_TIMEOUT = "data_timeout"
CONF_GRID_METER_ID = "grid_meter_id"

# Simultaneous Modbus TCP clients (MAX_CLIENTS in grid_meter.h)
MAX_CLIENTS = 2

# Optional per-phase keys; configuring a phase group enables 3-phase (3P.n) emulation.
# Keys are (voltage, current, power_import, power_export) per phase, passed to
# set_phase_sensors() with 0-based phase index 1 (L2) or 2 (L3).
PHASE_GROUPS = {
    1: ("voltage_l2", "current_l2", "power_import_l2", "power_export_l2"),
    2: ("voltage_l3", "current_l3", "power_import_l3", "power_export_l3"),
}


def ascii_string(value: object) -> str:
    """Validate a string that is packed byte-wise into Modbus registers."""
    value = cv.string_strict(value)
    if not value.isascii():
        raise cv.Invalid("must contain only ASCII characters")
    return value


def _phase_schema() -> dict:
    schema = {}
    for phase, keys in PHASE_GROUPS.items():
        group = f"phase_l{phase + 1}"
        for key in keys:
            schema[cv.Inclusive(key, group)] = cv.use_id(sensor.Sensor)
    return schema


def _consume_sockets(config: ConfigType) -> ConfigType:
    """Register the server's sockets, so the platform sizes the lwIP pools for them."""
    socket.consume_sockets(MAX_CLIENTS, DOMAIN)(config)
    socket.consume_sockets(1, DOMAIN, socket.SocketType.TCP_LISTEN)(config)
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(GridMeterComponent),
            cv.Required(CONF_POWER_IMPORT): cv.use_id(sensor.Sensor),
            cv.Required(CONF_POWER_EXPORT): cv.use_id(sensor.Sensor),
            cv.Required(CONF_VOLTAGE): cv.use_id(sensor.Sensor),
            cv.Required(CONF_CURRENT): cv.use_id(sensor.Sensor),
            cv.Required(CONF_ENERGY_IMP_T1): cv.use_id(sensor.Sensor),
            cv.Required(CONF_ENERGY_IMP_T2): cv.use_id(sensor.Sensor),
            cv.Required(CONF_ENERGY_EXP_T1): cv.use_id(sensor.Sensor),
            cv.Required(CONF_ENERGY_EXP_T2): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_FREQUENCY): cv.use_id(sensor.Sensor),
            cv.Optional(CONF_PORT, default=502): cv.port,
            cv.Optional(CONF_SERIAL_NUMBER): cv.All(ascii_string, cv.Length(max=14)),
            cv.Optional(
                CONF_DATA_TIMEOUT, default="30s"
            ): cv.positive_time_period_milliseconds,
            cv.Optional(CONF_ALLOWED_IPS): socket.IPV4_ALLOW_SCHEMA,
            **_phase_schema(),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _consume_sockets,
    cv.require_esphome_version(2026, 12, 0),
)


async def to_code(config: ConfigType) -> None:
    power_import = await cg.get_variable(config[CONF_POWER_IMPORT])
    power_export = await cg.get_variable(config[CONF_POWER_EXPORT])
    voltage = await cg.get_variable(config[CONF_VOLTAGE])
    current = await cg.get_variable(config[CONF_CURRENT])
    energy_import_t1 = await cg.get_variable(config[CONF_ENERGY_IMP_T1])
    energy_import_t2 = await cg.get_variable(config[CONF_ENERGY_IMP_T2])
    energy_export_t1 = await cg.get_variable(config[CONF_ENERGY_EXP_T1])
    energy_export_t2 = await cg.get_variable(config[CONF_ENERGY_EXP_T2])
    var = cg.new_Pvariable(
        config[CONF_ID],
        power_import,
        power_export,
        voltage,
        current,
        energy_import_t1,
        energy_import_t2,
        energy_export_t1,
        energy_export_t2,
        config[CONF_PORT],
    )

    for phase, (v_key, c_key, pi_key, pe_key) in PHASE_GROUPS.items():
        if v_key in config:
            v = await cg.get_variable(config[v_key])
            c = await cg.get_variable(config[c_key])
            pi = await cg.get_variable(config[pi_key])
            pe = await cg.get_variable(config[pe_key])
            cg.add(var.set_phase_sensors(phase, v, c, pi, pe))

    await cg.add_variable(var.set_frequency, config.get(CONF_FREQUENCY))
    cg.add_optional(var.set_serial_number, config.get(CONF_SERIAL_NUMBER))
    cg.add(var.set_data_timeout(config[CONF_DATA_TIMEOUT].total_milliseconds))

    socket.add_ipv4_allow(var.set_allow, config.get(CONF_ALLOWED_IPS), config[CONF_ID])

    await cg.register_component(var, config)

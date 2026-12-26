"""Schema validation tests — run without hardware, requires esphome installed."""

from collections.abc import Callable
import importlib
from types import ModuleType

import pytest

import esphome.config_validation as cv
import esphome.final_validate as fv
from esphome.types import ID, ConfigType

MINIMAL = {
    "manufacturer": "Solis",
    "model": "S6-GR1P3K-M",
    "rated_power": 3000,
    "ac_power": "ac_power",
    "ac_voltage": "ac_voltage",
    "ac_frequency": "ac_frequency",
    "temperature": "inverter_temp",
}


@pytest.fixture
def sunspec(load_component: Callable[[str], ModuleType]) -> ModuleType:
    return load_component("sunspec")


@pytest.fixture
def schema(sunspec: ModuleType) -> Callable[[ConfigType], ConfigType]:
    return sunspec.CONFIG_SCHEMA


def test_minimal_config_accepted(schema: Callable[[ConfigType], ConfigType]) -> None:
    result = schema(dict(MINIMAL))
    assert result["port"] == 502
    assert result["phases"] == 1
    assert result["serial_number"] == ""


@pytest.mark.parametrize("rated_power", [0, -1, 2_000_001])
def test_rated_power_out_of_range(
    schema: Callable[[ConfigType], ConfigType], rated_power: int
) -> None:
    """rated_power must be at least 1 W (WRtg 0 breaks limit calculations)."""
    with pytest.raises(cv.Invalid):
        schema({**MINIMAL, "rated_power": rated_power})


@pytest.mark.parametrize(
    ("rated_power", "sf"), [(1, 0), (3000, 0), (21844, 0), (21845, 1), (2_000_000, 2)]
)
def test_power_scale_factor(sunspec: ModuleType, rated_power: int, sf: int) -> None:
    """1.5x rated power must fit int16 at the chosen scale factor."""
    assert sunspec.power_scale_factor(rated_power) == sf
    assert rated_power * 1.5 / 10**sf <= 32767


def test_strings_must_be_ascii(schema: Callable[[ConfigType], ConfigType]) -> None:
    with pytest.raises(cv.Invalid, match="ASCII"):
        schema({**MINIMAL, "manufacturer": "Sólis"})


def test_string_length_limits(schema: Callable[[ConfigType], ConfigType]) -> None:
    assert schema({**MINIMAL, "model": "M" * 32})
    with pytest.raises(cv.Invalid):
        schema({**MINIMAL, "model": "M" * 33})
    with pytest.raises(cv.Invalid):
        schema({**MINIMAL, "version": "V" * 17})


def test_phase_sensor_requires_three_phases(
    schema: Callable[[ConfigType], ConfigType],
) -> None:
    with pytest.raises(cv.Invalid, match="phases: 3"):
        schema({**MINIMAL, "ac_current_phase_b": "current_l2"})
    assert schema({**MINIMAL, "phases": 3, "ac_current_phase_b": "current_l2"})


def test_modbus_write_back_keys_are_inclusive(
    schema: Callable[[ConfigType], ConfigType],
) -> None:
    """modbus_controller_id and power_limit_register must appear together."""
    with pytest.raises(cv.Invalid):
        schema({**MINIMAL, "modbus_controller_id": "modbus_master"})
    with pytest.raises(cv.Invalid):
        schema({**MINIMAL, "power_limit_register": 3051})
    assert schema(
        {
            **MINIMAL,
            "modbus_controller_id": "modbus_master",
            "power_limit_register": 3051,
        }
    )


def test_power_limit_register_is_uint16(
    schema: Callable[[ConfigType], ConfigType],
) -> None:
    with pytest.raises(cv.Invalid):
        schema(
            {
                **MINIMAL,
                "modbus_controller_id": "modbus_master",
                "power_limit_register": 65536,
            }
        )


def test_only_one_write_back_path(schema: Callable[[ConfigType], ConfigType]) -> None:
    """The number entity and direct register write-back are mutually exclusive."""
    with pytest.raises(cv.Invalid):
        schema(
            {
                **MINIMAL,
                "power_limit_number_id": "power_limit",
                "modbus_controller_id": "modbus_master",
                "power_limit_register": 3051,
            }
        )


def test_power_limit_multiply_needs_register(
    schema: Callable[[ConfigType], ConfigType],
) -> None:
    register = {"modbus_controller_id": "modbus_master", "power_limit_register": 3051}
    assert schema({**MINIMAL, **register, "power_limit_multiply": 100})
    with pytest.raises(cv.Invalid, match="power_limit_register"):
        schema({**MINIMAL, "power_limit_multiply": 100})
    # 100 % times the factor must fit the register
    with pytest.raises(cv.Invalid):
        schema({**MINIMAL, **register, "power_limit_multiply": 656})


def test_restore_full_power_needs_a_write_back(
    schema: Callable[[ConfigType], ConfigType],
) -> None:
    with pytest.raises(cv.Invalid, match="restore_full_power_after"):
        schema({**MINIMAL, "restore_full_power_after": "5min"})
    assert schema(
        {
            **MINIMAL,
            "restore_full_power_after": "5min",
            "power_limit_number_id": "power_limit",
        }
    )


def _final_validate(sunspec: ModuleType, full_config: dict, config: dict) -> None:
    token = fv.full_config.set(full_config)
    try:
        sunspec.FINAL_VALIDATE_SCHEMA(config)
    finally:
        fv.full_config.reset(token)


def test_duplicate_sunspec_port_rejected(sunspec: ModuleType) -> None:
    a, b = {"port": 502}, {"port": 502}
    with pytest.raises(cv.Invalid, match="unique port"):
        _final_validate(sunspec, {"sunspec": [a, b]}, a)
    c = {"port": 1502}
    _final_validate(sunspec, {"sunspec": [a, c]}, a)


def test_port_clash_with_grid_meter_rejected(sunspec: ModuleType) -> None:
    conf = {"port": 502}
    with pytest.raises(cv.Invalid, match="grid_meter"):
        _final_validate(sunspec, {"sunspec": [conf], "grid_meter": {"port": 502}}, conf)
    _final_validate(sunspec, {"sunspec": [conf], "grid_meter": {"port": 5020}}, conf)


class FakeFullConfig(dict):
    """A full config whose power_limit number is declared at number[0]."""

    def __init__(self, sunspec_config: ConfigType, number_config: ConfigType) -> None:
        super().__init__(sunspec=[sunspec_config], number=[number_config])

    def get_path_for_id(self, _id: ID) -> list[object]:
        return ["number", 0, "id"]

    def get_config_for_path(self, path: list[object]) -> ConfigType:
        return self[path[0]][path[1]]


@pytest.mark.parametrize(
    ("number_config", "error"),
    [
        ({"min_value": 0, "max_value": 110}, None),
        ({"min_value": -10, "max_value": 200}, None),
        ({}, None),  # a platform without a range cannot be checked
        ({"min_value": 0, "max_value": 100}, "max_value of at least 110"),
        ({"min_value": 5, "max_value": 110}, "min_value of at most 0"),
    ],
)
def test_power_limit_number_range(
    sunspec: ModuleType, number_config: ConfigType, error: str | None
) -> None:
    """The number must accept 0 % and 110 (limit disabled), or calls are dropped."""
    config = {"port": 502, "power_limit_number_id": ID("power_limit")}
    full = FakeFullConfig(config, {"id": ID("power_limit"), **number_config})
    if error is None:
        _final_validate(sunspec, full, config)
    else:
        with pytest.raises(cv.Invalid, match=error):
            _final_validate(sunspec, full, config)


def test_allowed_ips(schema: Callable[[ConfigType], ConfigType]) -> None:
    """allowed_ips takes IPv4 addresses and networks, not IPv6 or garbage."""
    result = schema({**MINIMAL, "allowed_ips": "192.168.1.20"})
    assert [str(net) for net in result["allowed_ips"]] == ["192.168.1.20/32"]
    assert "allowed_ips" not in schema(dict(MINIMAL))
    for bad in ("fe80::1", "not-an-ip"):
        with pytest.raises(cv.Invalid):
            schema({**MINIMAL, "allowed_ips": bad})


def test_sockets_registered(schema: Callable[[ConfigType], ConfigType]) -> None:
    """Each instance registers max_connections client sockets and 1 listening socket."""
    from esphome.components import socket
    from esphome.core import CORE

    CORE.data.pop(socket.KEY_SOCKET_CONSUMERS_TCP, None)
    CORE.data.pop(socket.KEY_SOCKET_CONSUMERS_TCP_LISTEN, None)
    schema({**MINIMAL, "max_connections": 3})
    schema({**MINIMAL, "port": 1502})  # default max_connections: 4
    assert CORE.data[socket.KEY_SOCKET_CONSUMERS_TCP] == {"sunspec": 7}
    assert CORE.data[socket.KEY_SOCKET_CONSUMERS_TCP_LISTEN] == {"sunspec": 2}


def test_strings_schema(schema: Callable[[ConfigType], ConfigType]) -> None:
    config = schema({**MINIMAL, "strings": [{"power": "east"}]})
    assert config["strings"][0]["name"] == ""
    with pytest.raises(cv.Invalid, match="at least one"):
        schema({**MINIMAL, "strings": [{"name": "East"}]})
    with pytest.raises(cv.Invalid):
        schema({**MINIMAL, "strings": [{"name": "x" * 17, "power": "east"}]})
    with pytest.raises(cv.Invalid):
        schema({**MINIMAL, "strings": [{"power": "east"}] * 9})


def test_limit_feedback_needs_a_write_back(
    schema: Callable[[ConfigType], ConfigType],
) -> None:
    feedback = {"power_limit_feedback": "reported_limit"}
    with pytest.raises(cv.Invalid, match="power_limit_feedback"):
        schema({**MINIMAL, **feedback})
    write_back = {"power_limit_number_id": "power_limit"}
    assert schema({**MINIMAL, **write_back, **feedback})
    with pytest.raises(cv.Invalid, match="power_limit_feedback_delay"):
        schema({**MINIMAL, **write_back, "power_limit_feedback_delay": "30s"})


def test_limit_mismatch_needs_feedback(sunspec: ModuleType) -> None:
    module = importlib.import_module("components.sunspec.binary_sensor")

    class Full(dict):
        def get_path_for_id(self, _id: ID) -> list[object]:
            return ["sunspec", 0, "id"]

        def get_config_for_path(self, path: list[object]) -> ConfigType:
            return self[path[0]][path[1]]

    def validate(hub: ConfigType) -> None:
        token = fv.full_config.set(Full(sunspec=[hub]))
        try:
            module.FINAL_VALIDATE_SCHEMA(
                {"sunspec_id": ID("server"), "limit_mismatch": {}}
            )
        finally:
            fv.full_config.reset(token)

    with pytest.raises(cv.Invalid, match="power_limit_feedback"):
        validate({"id": ID("server")})
    validate({"id": ID("server"), "power_limit_feedback": ID("reported")})

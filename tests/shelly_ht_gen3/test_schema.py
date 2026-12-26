"""Schema validation tests — run without hardware, requires esphome installed.

The hub schema itself (pins) needs a target platform; the compile tests in
tests/components/shelly_ht_gen3 cover it.
"""

from collections.abc import Callable, Iterator
import contextlib
import importlib
from types import ModuleType

import pytest

import esphome.config_validation as cv
from esphome.core import ID
from esphome.types import ConfigType

BATTERY = {"adc_sensor": "adc", "presence_sensor": "presence", "power_enable": "en"}


@pytest.fixture
def shelly(load_component: Callable[[str], ModuleType]) -> ModuleType:
    return load_component("shelly_ht_gen3")


def test_battery_defaults(shelly: ModuleType) -> None:
    result = shelly.BATTERY_SCHEMA(dict(BATTERY))
    assert result["divider"] == pytest.approx(2.263)
    assert result["empty_voltage"] == pytest.approx(4.0)
    assert result["full_voltage"] == pytest.approx(6.0)
    assert result["low_level"] == pytest.approx(0.1)
    assert result["update_interval"].total_milliseconds == 15000


@pytest.mark.parametrize("key", list(BATTERY))
def test_battery_needs_hardware_references(shelly: ModuleType, key: str) -> None:
    config = {k: v for k, v in BATTERY.items() if k != key}
    with pytest.raises(cv.Invalid, match=key):
        shelly.BATTERY_SCHEMA(config)


def test_battery_voltage_range_order(shelly: ModuleType) -> None:
    with pytest.raises(cv.Invalid, match="empty_voltage must be below full_voltage"):
        shelly.BATTERY_SCHEMA({**BATTERY, "empty_voltage": "6V", "full_voltage": "4V"})


def test_siekoo_font_not_offered(shelly: ModuleType) -> None:
    """Siekoo is CC-BY-NC-ND licensed and deliberately not included."""
    assert set(shelly.FONTS) == {"seg7alpha", "classic"}


def test_icons_map_to_distinct_enums(shelly: ModuleType) -> None:
    enums = [str(icon) for icon in shelly.ICONS.values()]
    assert len(set(enums)) == len(enums) == 7


class FakeFullConfig(dict):
    def __init__(self, hub_config: ConfigType) -> None:
        super().__init__(shelly_ht_gen3=hub_config)

    def get_path_for_id(self, _id: ID) -> list[object]:
        return ["shelly_ht_gen3", "id"]

    def get_config_for_path(self, path: list[object]) -> ConfigType:
        return self[path[0]]


@contextlib.contextmanager
def full_config(hub_config: ConfigType) -> Iterator[None]:
    import esphome.final_validate as fv

    token = fv.full_config.set(FakeFullConfig(hub_config))
    try:
        yield
    finally:
        fv.full_config.reset(token)


@pytest.mark.parametrize(
    ("platform", "key"),
    [
        ("sensor", "battery_voltage"),
        ("sensor", "battery_level"),
        ("binary_sensor", "external_power"),
        ("binary_sensor", "low_battery"),
    ],
)
def test_battery_entities_need_battery_block(
    shelly: ModuleType, platform: str, key: str
) -> None:
    module = importlib.import_module(f"components.shelly_ht_gen3.{platform}")
    config = {"shelly_ht_gen3_id": ID("ht"), key: {}}
    with full_config({}), pytest.raises(cv.Invalid, match="needs a battery block"):
        module.FINAL_VALIDATE_SCHEMA(config)
    with full_config({"battery": BATTERY}):
        module.FINAL_VALIDATE_SCHEMA(config)


def test_platforms_without_battery_entities_pass(shelly: ModuleType) -> None:
    module = importlib.import_module("components.shelly_ht_gen3.sensor")
    with full_config({}):
        module.FINAL_VALIDATE_SCHEMA({"shelly_ht_gen3_id": ID("ht")})

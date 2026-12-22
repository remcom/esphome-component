"""Test-only voltage sampler for host builds: always measures the configured voltage."""

import esphome.codegen as cg
from esphome.components import voltage_sampler
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_VOLTAGE
from esphome.types import ConfigType

AUTO_LOAD = ["voltage_sampler"]

FakeADC = cg.esphome_ns.namespace("fake_adc").class_(
    "FakeADC", voltage_sampler.VoltageSampler
)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(FakeADC),
        cv.Required(CONF_VOLTAGE): cv.voltage,
    }
)


async def to_code(config: ConfigType) -> None:
    cg.new_Pvariable(config[CONF_ID], config[CONF_VOLTAGE])

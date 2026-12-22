"""Test-only I2C bus for host builds: every transaction goes to the test over a Unix socket.

ESPHome's host I2C needs Linux i2c-dev and real hardware. This bus lets a test play the device, on
macOS too. Configs using it set `i2c: []`, which loads the i2c component without a bus.
"""

import esphome.codegen as cg
from esphome.components import i2c
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_PATH
from esphome.types import ConfigType

DEPENDENCIES = ["i2c"]

FakeI2CBus = cg.esphome_ns.namespace("fake_i2c").class_(
    "FakeI2CBus", i2c.I2CBus, cg.Component
)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(FakeI2CBus),
        # Unix socket the test listens on
        cv.Required(CONF_PATH): cv.string_strict,
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config: ConfigType) -> None:
    var = cg.new_Pvariable(config[CONF_ID], config[CONF_PATH])
    await cg.register_component(var, config)

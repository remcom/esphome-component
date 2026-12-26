import esphome.codegen as cg
from esphome.components import text_sensor
import esphome.config_validation as cv
from esphome.const import CONF_ID, ENTITY_CATEGORY_DIAGNOSTIC
from esphome.types import ConfigType

from . import (
    CONF_AQARA_FP2_ACCEL_ID,
    CONF_AQARA_FP2_ID,
    MODE_SLEEP,
    MODE_ZONE_DETECTION,
    FP2Accel,
    FP2Component,
    require_accel_for,
    require_mode,
)

DEPENDENCIES = ["aqara_fp2"]

CONF_ORIENTATION = "orientation"
CONF_POSTURE = "posture"
CONF_RADAR_VERSION = "radar_version"
CONF_SLEEP_STATE = "sleep_state"

MAX_TARGETS = 5  # MAX_TARGETS in aqara_fp2.h
TARGETS = [f"target_{n + 1}" for n in range(MAX_TARGETS)]

ICON_CHIP = "mdi:chip"
ICON_HUMAN = "mdi:human-handsup"
ICON_SCREEN_ROTATION = "mdi:screen-rotation"
ICON_SLEEP = "mdi:sleep"

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(CONF_ID): cv.declare_id(cg.EntityBase),
            cv.GenerateID(CONF_AQARA_FP2_ID): cv.use_id(FP2Component),
            cv.Optional(CONF_AQARA_FP2_ACCEL_ID): cv.use_id(FP2Accel),
            cv.Optional(CONF_RADAR_VERSION): text_sensor.text_sensor_schema(
                entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
                icon=ICON_CHIP,
            ),
            cv.Optional(CONF_SLEEP_STATE): text_sensor.text_sensor_schema(
                icon=ICON_SLEEP,
            ),
            **{
                cv.Optional(target): cv.Schema(
                    {
                        cv.Required(CONF_POSTURE): text_sensor.text_sensor_schema(
                            icon=ICON_HUMAN,
                        ),
                    }
                )
                for target in TARGETS
            },
            cv.Optional(CONF_ORIENTATION): text_sensor.text_sensor_schema(
                entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
                icon=ICON_SCREEN_ROTATION,
            ),
        }
    ),
    require_accel_for(CONF_ORIENTATION),
)


def _final_validate(config: ConfigType) -> None:
    require_mode((MODE_SLEEP,), CONF_SLEEP_STATE)(config)
    require_mode((MODE_ZONE_DETECTION,), *TARGETS)(config)


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config: ConfigType) -> None:
    hub = await cg.get_variable(config[CONF_AQARA_FP2_ID])
    text_sensors = text_sensor.sub_text_sensors(config)
    await text_sensors(CONF_RADAR_VERSION, hub.set_radar_version_text_sensor)
    await text_sensors(CONF_SLEEP_STATE, hub.set_sleep_state_text_sensor)
    for index, target in enumerate(TARGETS):
        if (target_config := config.get(target)) is not None:
            sens = await text_sensor.new_text_sensor(target_config[CONF_POSTURE])
            cg.add(hub.set_target_posture_text_sensor(index, sens))
    if (accel_id := config.get(CONF_AQARA_FP2_ACCEL_ID)) is not None:
        accel = await cg.get_variable(accel_id)
        await text_sensors(CONF_ORIENTATION, accel.set_orientation_text_sensor)

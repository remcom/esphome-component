import esphome.codegen as cg
from esphome.components import text_sensor
import esphome.config_validation as cv
from esphome.const import CONF_FORMAT
from esphome.types import ConfigType

from . import CONF_IMMICH_ID, Immich

DEPENDENCIES = ["immich"]

CONF_PHOTO_DATE = "photo_date"
CONF_PHOTO_LOCATION = "photo_location"

ICON_CALENDAR = "mdi:calendar"
ICON_MAP_MARKER = "mdi:map-marker"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_IMMICH_ID): cv.use_id(Immich),
        cv.Optional(CONF_PHOTO_DATE): text_sensor.text_sensor_schema(
            icon=ICON_CALENDAR
        ).extend(
            {
                # strftime format; only the date is known
                cv.Optional(CONF_FORMAT, default="%Y-%m-%d"): cv.All(
                    cv.string_strict, cv.Length(min=1, max=64)
                ),
            }
        ),
        cv.Optional(CONF_PHOTO_LOCATION): text_sensor.text_sensor_schema(
            icon=ICON_MAP_MARKER
        ),
    }
)


async def to_code(config: ConfigType) -> None:
    hub = await cg.get_variable(config[CONF_IMMICH_ID])
    text_sensors = text_sensor.sub_text_sensors(config)
    await text_sensors(CONF_PHOTO_DATE, hub.set_photo_date_text_sensor)
    await text_sensors(CONF_PHOTO_LOCATION, hub.set_photo_location_text_sensor)
    if (photo_date := config.get(CONF_PHOTO_DATE)) is not None:
        cg.add(hub.set_date_format(photo_date[CONF_FORMAT]))

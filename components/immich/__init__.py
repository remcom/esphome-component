from datetime import date, timedelta

from esphome import automation
import esphome.codegen as cg
from esphome.components import time as time_
from esphome.components.http_request import CONF_HTTP_REQUEST_ID, HttpRequestComponent
from esphome.components.online_image.image import OnlineImage
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_TIME_ID, CONF_URL
from esphome.types import ConfigType

AUTO_LOAD = ["json"]
CODEOWNERS = ["@remcom"]
# online_image is not listed as a dependency because it is configured as a
# platform of `image:`; cv.use_id(OnlineImage) already requires an instance.
DEPENDENCIES = ["http_request"]
DOMAIN = "immich"
MULTI_CONF = True

CONF_API_KEY = "api_key"
CONF_ALBUM_ID = "album_id"
CONF_DAYS = "days"
CONF_FALLBACK = "fallback"
CONF_FAVORITES = "favorites"
CONF_IMAGE_ID = "image_id"
CONF_IMMICH_ID = "immich_id"
CONF_ON_THIS_DAY = "on_this_day"
CONF_PERSON_ID = "person_id"
CONF_TAKEN_AFTER = "taken_after"
CONF_TAKEN_BEFORE = "taken_before"
CONF_YEARS = "years"

immich_ns = cg.esphome_ns.namespace("immich")
Immich = immich_ns.class_("Immich", cg.PollingComponent)


def _validate_selection(config: ConfigType) -> ConfigType:
    keys = (
        CONF_ALBUM_ID,
        CONF_PERSON_ID,
        CONF_TAKEN_AFTER,
        CONF_TAKEN_BEFORE,
        CONF_ON_THIS_DAY,
    )
    if not (config[CONF_FAVORITES] or any(key in config for key in keys)):
        raise cv.Invalid(
            f"Nothing to show: set {', '.join(keys)} or {CONF_FAVORITES}: true"
        )
    after, before = config.get(CONF_TAKEN_AFTER), config.get(CONF_TAKEN_BEFORE)
    if CONF_ON_THIS_DAY in config and (after or before):
        raise cv.Invalid(
            f"{CONF_ON_THIS_DAY} cannot be combined with {CONF_TAKEN_AFTER} or "
            f"{CONF_TAKEN_BEFORE}",
            path=[CONF_ON_THIS_DAY],
        )
    if after and before and after >= before:
        raise cv.Invalid(
            f"{CONF_TAKEN_BEFORE} must be later than {CONF_TAKEN_AFTER}",
            path=[CONF_TAKEN_BEFORE],
        )
    return config


def _date(value: object) -> date:
    """A date as YYYY-MM-DD."""
    try:
        return date.fromisoformat(cv.string(value))
    except ValueError as err:
        raise cv.Invalid(f"Expected a date as YYYY-MM-DD: {err}") from err


ON_THIS_DAY_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_TIME_ID): cv.use_id(time_.RealTimeClock),
        cv.Optional(CONF_YEARS, default=20): cv.int_range(min=1, max=64),
        # Also photos from up to this many days before and after
        cv.Optional(CONF_DAYS, default=0): cv.int_range(min=0, max=30),
        # Any photo when there is none of this day
        cv.Optional(CONF_FALLBACK, default=True): cv.boolean,
    }
)


UUID_LIST = cv.All(cv.ensure_list(cv.uuid), cv.Length(min=1, max=32))

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(Immich),
            cv.GenerateID(CONF_HTTP_REQUEST_ID): cv.use_id(HttpRequestComponent),
            cv.Required(CONF_URL): cv.url,
            cv.Required(CONF_API_KEY): cv.string_strict,
            # With several albums or people, one of each is picked for every photo
            cv.Optional(CONF_ALBUM_ID): UUID_LIST,
            cv.Optional(CONF_PERSON_ID): UUID_LIST,
            cv.Optional(CONF_FAVORITES, default=False): cv.boolean,
            # From the start of the first date until the start of the second one
            cv.Optional(CONF_TAKEN_AFTER): _date,
            cv.Optional(CONF_TAKEN_BEFORE): _date,
            cv.Optional(CONF_ON_THIS_DAY): ON_THIS_DAY_SCHEMA,
            cv.Required(CONF_IMAGE_ID): cv.use_id(OnlineImage),
        }
    ).extend(cv.polling_component_schema("30s")),
    _validate_selection,
    cv.require_esphome_version(2026, 12, 0),
)


async def to_code(config: ConfigType) -> None:
    image = await cg.get_variable(config[CONF_IMAGE_ID])
    base_url = config[CONF_URL].rstrip("/")
    var = cg.new_Pvariable(
        config[CONF_ID],
        image,
        base_url,
        f"{base_url}/api/search/random",
        config[CONF_API_KEY],
    )
    await cg.register_component(var, config)
    await cg.register_parented(var, config[CONF_HTTP_REQUEST_ID])
    if (album_ids := config.get(CONF_ALBUM_ID)) is not None:
        cg.add(var.set_album_ids([str(album_id) for album_id in album_ids]))
    if (person_ids := config.get(CONF_PERSON_ID)) is not None:
        cg.add(var.set_person_ids([str(person_id) for person_id in person_ids]))
    cg.add(var.set_favorites(config[CONF_FAVORITES]))
    after, before = config.get(CONF_TAKEN_AFTER), config.get(CONF_TAKEN_BEFORE)
    if after or before:
        # Immich includes both ends
        cg.add(
            var.set_taken_range(
                f"{after}T00:00:00.000Z" if after else "",
                f"{before - timedelta(days=1)}T23:59:59.999Z" if before else "",
            )
        )
    if (on_this_day := config.get(CONF_ON_THIS_DAY)) is not None:
        cg.add_define("USE_IMMICH_ON_THIS_DAY")
        cg.add(
            var.set_on_this_day(
                await cg.get_variable(on_this_day[CONF_TIME_ID]),
                on_this_day[CONF_YEARS],
                on_this_day[CONF_DAYS],
                on_this_day[CONF_FALLBACK],
            )
        )


IMMICH_ACTION_SCHEMA = automation.maybe_simple_id(
    {
        cv.GenerateID(): cv.use_id(Immich),
    }
)

# No C++ action classes: each action is one call on the component
for _name, _call in (
    ("start", "start()"),
    ("stop", "stop()"),
    ("next_image", "next_image()"),
):
    automation.register_apply_action(
        f"immich.{_name}", IMMICH_ACTION_SCHEMA, automation.ApplyCall(_call)
    )


def _album_id(value: object) -> str:
    """An album UUID, or an empty string for the configured albums."""
    if value == "":
        return ""
    return str(cv.uuid(value))


automation.register_apply_action(
    "immich.set_album",
    cv.Schema(
        {
            cv.GenerateID(): cv.use_id(Immich),
            cv.Required(CONF_ALBUM_ID): cv.templatable(_album_id),
        }
    ),
    automation.ApplyCall("set_album({})", ((CONF_ALBUM_ID, cg.std_string),)),
)

automation.register_apply_condition(
    "immich.is_running", IMMICH_ACTION_SCHEMA, "is_running()"
)

from esphome import automation
import esphome.codegen as cg
from esphome.components.http_request import CONF_HTTP_REQUEST_ID, HttpRequestComponent
from esphome.components.online_image.image import OnlineImage
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_URL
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
CONF_FAVORITES = "favorites"
CONF_IMAGE_ID = "image_id"
CONF_IMMICH_ID = "immich_id"
CONF_PERSON_ID = "person_id"

immich_ns = cg.esphome_ns.namespace("immich")
Immich = immich_ns.class_("Immich", cg.PollingComponent)


def _validate_selection(config: ConfigType) -> ConfigType:
    if not (
        CONF_ALBUM_ID in config or CONF_PERSON_ID in config or config[CONF_FAVORITES]
    ):
        raise cv.Invalid(
            f"Nothing to show: set {CONF_ALBUM_ID}, {CONF_PERSON_ID} or "
            f"{CONF_FAVORITES}: true"
        )
    return config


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

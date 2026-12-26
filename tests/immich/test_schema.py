"""Schema validation tests — run without hardware, requires esphome installed."""

from collections.abc import Callable
from types import ModuleType

import pytest

from esphome import automation
import esphome.config_validation as cv
from esphome.types import ConfigType

ALBUM_ID = "9c5e2bd7-3b0f-4bb1-90b4-4a2e0e6a7b3d"
PERSON_ID = "4b0e7c52-9d1f-4c8a-a3e6-1f2d3c4b5a69"

REQUIRED = {
    "url": "http://immich.local:2283",
    "api_key": "TestApiKey123",
    "album_id": ALBUM_ID,
    "image_id": "slideshow_image",
}


@pytest.fixture
def immich(load_component: Callable[[str], ModuleType]) -> ModuleType:
    return load_component("immich")


@pytest.fixture
def schema(immich: ModuleType) -> Callable[[ConfigType], ConfigType]:
    return immich.CONFIG_SCHEMA


def test_valid_config_accepted(schema: Callable[[ConfigType], ConfigType]) -> None:
    result = schema(REQUIRED)
    assert [str(album) for album in result["album_id"]] == [ALBUM_ID]
    assert result["favorites"] is False
    assert result["update_interval"].total_milliseconds == 30000


@pytest.mark.parametrize("key", REQUIRED)
def test_required_keys(schema: Callable[[ConfigType], ConfigType], key: str) -> None:
    partial = {k: v for k, v in REQUIRED.items() if k != key}
    with pytest.raises(cv.Invalid, match=key):
        schema(partial)


def test_album_id_must_be_uuid(schema: Callable[[ConfigType], ConfigType]) -> None:
    with pytest.raises(cv.Invalid):
        schema({**REQUIRED, "album_id": "not-a-uuid"})


def test_url_must_be_valid(schema: Callable[[ConfigType], ConfigType]) -> None:
    with pytest.raises(cv.Invalid):
        schema({**REQUIRED, "url": "immich.local"})


def test_update_interval_configurable(
    schema: Callable[[ConfigType], ConfigType],
) -> None:
    result = schema({**REQUIRED, "update_interval": "2min"})
    assert result["update_interval"].total_milliseconds == 120000


@pytest.mark.parametrize(
    "selection",
    [
        {"album_id": [ALBUM_ID, PERSON_ID]},
        {"person_id": PERSON_ID},
        {"favorites": True},
        {"taken_after": "2020-01-01"},
        {"on_this_day": {}},
        {"album_id": ALBUM_ID, "person_id": [PERSON_ID], "favorites": True},
    ],
)
def test_photo_selection(
    schema: Callable[[ConfigType], ConfigType], selection: ConfigType
) -> None:
    """Albums, people and favourites, on their own or combined."""
    base = {k: v for k, v in REQUIRED.items() if k != "album_id"}
    assert schema({**base, **selection})


@pytest.mark.usefixtures("immich")
def test_set_album_id() -> None:
    schema = automation.ACTION_REGISTRY["immich.set_album"].schema
    assert schema({"id": "my_immich", "album_id": ALBUM_ID})["album_id"] == ALBUM_ID
    assert schema({"id": "my_immich", "album_id": ""})["album_id"] == ""
    with pytest.raises(cv.Invalid):
        schema({"id": "my_immich", "album_id": "holiday"})


@pytest.mark.usefixtures("immich")
@pytest.mark.parametrize(
    "action", ["immich.start", "immich.stop", "immich.next_image", "immich.set_album"]
)
def test_actions_registered(action: str) -> None:
    """Apply actions (no C++ classes) plus the is_running condition."""
    assert action in automation.ACTION_REGISTRY
    assert "immich.is_running" in automation.CONDITION_REGISTRY


def test_dates(schema: Callable[[ConfigType], ConfigType]) -> None:
    config = schema(
        {**REQUIRED, "taken_after": "2020-01-01", "taken_before": "2021-01-01"}
    )
    assert str(config["taken_after"]) == "2020-01-01"
    for invalid in (
        {"taken_after": "01-01-2020"},
        {"taken_after": "2021-01-01", "taken_before": "2021-01-01"},
        {"taken_after": "2020-01-01", "on_this_day": {}},
    ):
        with pytest.raises(cv.Invalid):
            schema({**REQUIRED, **invalid})


def test_on_this_day_defaults(schema: Callable[[ConfigType], ConfigType]) -> None:
    options = schema({**REQUIRED, "on_this_day": {}})["on_this_day"]
    assert (options["years"], options["days"], options["fallback"]) == (20, 0, True)
    with pytest.raises(cv.Invalid):
        schema({**REQUIRED, "on_this_day": {"years": 65}})

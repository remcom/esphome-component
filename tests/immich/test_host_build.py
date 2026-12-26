"""Slideshow timing against a fake Immich server.

Build:  esphome compile tests/components/immich/test-fake-server.host.yaml
        esphome compile tests/components/immich/test-on-this-day.host.yaml
Run:    pytest tests/immich/test_host_build.py --host-builds -v
"""

import asyncio
from collections.abc import Callable, Iterator
from datetime import UTC, datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import struct
import threading
import time
from typing import Any

from aioesphomeapi import APIClient
import pytest

SERVER_PORT = 5024
API_PORT = 6065
UPDATE_INTERVAL_S = 3
ASSET_ID = "0f9d8c7b-1a2b-4c3d-8e4f-5a6b7c8d9e0f"
# album_id in test-fake-server.host.yaml
ALBUM_IDS = {
    "9c5e2bd7-3b0f-4bb1-90b4-4a2e0e6a7b3d",
    "1d2c3b4a-5f6e-4a7b-8c9d-0e1f2a3b4c5d",
}
HOLIDAY_ALBUM_ID = "7e6d5c4b-3a29-4180-9f0e-d1c2b3a49586"
ASSET = {
    "id": ASSET_ID,
    "localDateTime": "2023-07-14T18:32:10.000Z",
    "exifInfo": {"city": "Lisbon", "country": "Portugal"},
}


def bmp(size: int = 2) -> bytes:
    """A square 24-bit image; rows are padded to 4 bytes."""
    pixels = bytes(size * ((size * 3 + 3) // 4 * 4))
    header = struct.pack("<2sIHHI", b"BM", 54 + len(pixels), 0, 0, 54)
    info = struct.pack(
        "<IiiHHIIiiII", 40, size, size, 1, 24, 0, len(pixels), 0, 0, 0, 0
    )
    return header + info + pixels


class FakeImmich(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self) -> None:
        self.searches: list[float] = []
        self.photos: list[float] = []
        self.bodies: list[dict] = []
        self.empty_albums: set[str] = set()
        self.years: set[str] | None = None  # that have photos; None = all
        self.photo = bmp()
        self.program: Any = None
        super().__init__(("127.0.0.1", SERVER_PORT), Handler)


class Handler(BaseHTTPRequestHandler):
    server: FakeImmich

    def _answer(self, content_type: str, body: bytes) -> None:
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self) -> None:
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert self.path == "/api/search/random"
        self.server.searches.append(time.monotonic())
        self.server.bodies.append(body)
        albums = body.get("albumIds")
        empty = albums is not None and self.server.empty_albums.issuperset(albums)
        if self.server.years is not None and "takenAfter" in body:
            empty = body["takenAfter"][:4] not in self.server.years
        self._answer("application/json", json.dumps([] if empty else [ASSET]).encode())

    def do_GET(self) -> None:
        if ASSET_ID in self.path:
            self.server.photos.append(time.monotonic())
        self._answer("image/bmp", self.server.photo)

    def log_message(self, format: str, *args: object) -> None:
        pass


def _serve(start_host_program: Callable, device: str) -> Iterator[FakeImmich]:
    server = FakeImmich()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        server.program = start_host_program("immich", device)
        server.program.wait_log(r"Immich", timeout=10)
        yield server
    finally:
        server.shutdown()
        server.server_close()


@pytest.fixture
def immich(start_host_program: Callable) -> Iterator[FakeImmich]:
    yield from _serve(start_host_program, "immich-fake-server-host")


@pytest.fixture
def on_this_day(start_host_program: Callable) -> Iterator[FakeImmich]:
    """test-on-this-day.host.yaml: the last 4 years, one day before and after."""
    yield from _serve(start_host_program, "immich-on-this-day-host")


def test_every_photo_stays_for_the_update_interval(
    immich: FakeImmich, press_button: Callable
) -> None:
    press_button(API_PORT, "Start")
    time.sleep(2 * UPDATE_INTERVAL_S + 1)
    press_button(API_PORT, "Stop")
    assert len(immich.searches) == 3
    gaps = [b - a for a, b in zip(immich.searches, immich.searches[1:], strict=False)]
    assert gaps == pytest.approx([UPDATE_INTERVAL_S] * 2, abs=0.5)
    assert len(immich.photos) == 3

    time.sleep(UPDATE_INTERVAL_S + 1)
    assert len(immich.searches) == 3, "slideshow went on after stop"


def test_stop_cancels_the_search_in_flight(
    immich: FakeImmich, press_button: Callable
) -> None:
    press_button(API_PORT, "Start and stop")
    time.sleep(1.5)
    assert not immich.photos


def test_next_image_works_while_stopped(
    immich: FakeImmich, press_button: Callable
) -> None:
    press_button(API_PORT, "Next image")
    time.sleep(1.5)
    assert len(immich.photos) == 1


def test_search_body(immich: FakeImmich, press_button: Callable) -> None:
    """One random favourite from one of the albums: Immich wants photos to be in all albums listed."""
    press_button(API_PORT, "Next image")
    time.sleep(1)
    (body,) = immich.bodies
    (album,) = body.pop("albumIds")
    assert album in ALBUM_IDS
    assert body == {
        "size": 1,
        "type": "IMAGE",
        "isFavorite": True,
        "takenAfter": "2020-01-01T00:00:00.000Z",
        "takenBefore": "2023-12-31T23:59:59.999Z",
        "withExif": True,
        "withPeople": False,
    }


def test_caption(immich: FakeImmich, press_button: Callable) -> None:
    press_button(API_PORT, "Next image")
    immich.program.wait_log(r"'Photo date' >> '14-07-2023'")
    immich.program.wait_log(r"'Photo location' >> 'Lisbon, Portugal'")


def test_empty_album_tries_another(immich: FakeImmich, press_button: Callable) -> None:
    empty = "9c5e2bd7-3b0f-4bb1-90b4-4a2e0e6a7b3d"
    immich.empty_albums = {empty}
    for _ in range(4):
        press_button(API_PORT, "Next image")
        time.sleep(1)
    assert len(immich.photos) >= 3
    assert not immich.empty_albums.issuperset(immich.bodies[-1]["albumIds"])


def test_album_changed_at_runtime(immich: FakeImmich, press_button: Callable) -> None:
    press_button(API_PORT, "Holiday album")
    time.sleep(1)
    assert immich.bodies[-1]["albumIds"] == [HOLIDAY_ALBUM_ID]
    assert immich.photos


def test_next_image_while_loading_is_not_lost(
    immich: FakeImmich, press_button: Callable
) -> None:
    immich.photo = bmp(1000)  # decoded in pieces, over many loops
    press_button(API_PORT, "Skip twice")
    immich.program.wait_log(r"Image still loading, showing the next one after it")
    time.sleep(3)
    assert len(immich.photos) == 2


def set_date(year: int, month: int, day: int) -> None:
    async def run() -> None:
        client = APIClient("127.0.0.1", API_PORT, None)
        await client.connect(login=True)
        try:
            entities, _ = await client.list_entities_services()
            key = next(e.key for e in entities if e.name == "Clock")
            noon = datetime(year, month, day, 12, tzinfo=UTC)
            client.number_command(key, noon.timestamp())
            await asyncio.sleep(0.2)
        finally:
            await client.disconnect()

    asyncio.run(run())


def test_on_this_day(on_this_day: FakeImmich, press_button: Callable) -> None:
    """Tries every year once, and remembers which ones have no photos of this day."""
    immich = on_this_day
    immich.years = {"2024"}
    set_date(2026, 7, 15)
    for _ in range(3):
        press_button(API_PORT, "Next image")
        time.sleep(1)
    assert len(immich.photos) == 3
    ranges = [(b["takenAfter"], b["takenBefore"]) for b in immich.bodies]
    # July 14 to 16 in Amsterdam, which is 2 hours ahead of UTC
    assert ranges[-1] == ("2024-07-13T22:00:00.000Z", "2024-07-16T21:59:59.999Z")
    others = [r[0][:4] for r in ranges if not r[0].startswith("2024")]
    assert len(others) == len(set(others))
    assert set(others) <= {"2022", "2023", "2025"}


def test_on_this_day_falls_back_to_any_photo(
    on_this_day: FakeImmich, press_button: Callable
) -> None:
    immich = on_this_day
    # Without the time there is no "this day"
    press_button(API_PORT, "Next image")
    time.sleep(1)
    assert len(immich.photos) == 1
    assert "takenAfter" not in immich.bodies[-1]

    # February 29: the 28th in other years; in winter Amsterdam is 1 hour ahead of UTC
    immich.years = set()
    immich.bodies.clear()
    set_date(2028, 2, 29)
    press_button(API_PORT, "Next image")
    time.sleep(1.5)
    assert len(immich.photos) == 2
    ranges = {b["takenAfter"]: b["takenBefore"] for b in immich.bodies[:-1]}
    assert ranges == {
        "2027-02-26T23:00:00.000Z": "2027-03-01T22:59:59.999Z",
        "2026-02-26T23:00:00.000Z": "2026-03-01T22:59:59.999Z",
        "2025-02-26T23:00:00.000Z": "2025-03-01T22:59:59.999Z",
        "2024-02-27T23:00:00.000Z": "2024-03-01T22:59:59.999Z",
    }
    assert "takenAfter" not in immich.bodies[-1]

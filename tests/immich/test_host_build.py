"""Slideshow timing against a fake Immich server.

Build:  esphome compile tests/components/immich/test-fake-server.host.yaml
Run:    pytest tests/immich/test_host_build.py --host-builds -v
"""

from collections.abc import Callable, Iterator
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import struct
import threading
import time

import pytest

SERVER_PORT = 5024
API_PORT = 6065
UPDATE_INTERVAL_S = 3
ASSET_ID = "0f9d8c7b-1a2b-4c3d-8e4f-5a6b7c8d9e0f"


def bmp() -> bytes:
    """A 2x2 24-bit image; rows are padded to 4 bytes."""
    pixels = bytes(2 * 8)
    header = struct.pack("<2sIHHI", b"BM", 54 + len(pixels), 0, 0, 54)
    info = struct.pack("<IiiHHIIiiII", 40, 2, 2, 1, 24, 0, len(pixels), 0, 0, 0, 0)
    return header + info + pixels


class FakeImmich(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self) -> None:
        self.searches: list[float] = []
        self.photos: list[float] = []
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
        self.rfile.read(int(self.headers["Content-Length"]))
        assert self.path == "/api/search/random"
        self.server.searches.append(time.monotonic())
        self._answer("application/json", json.dumps([{"id": ASSET_ID}]).encode())

    def do_GET(self) -> None:
        if ASSET_ID in self.path:
            self.server.photos.append(time.monotonic())
        self._answer("image/bmp", bmp())

    def log_message(self, format: str, *args: object) -> None:
        pass


@pytest.fixture
def immich(start_host_program: Callable) -> Iterator[FakeImmich]:
    server = FakeImmich()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    program = start_host_program("immich", "immich-fake-server-host")
    program.wait_log(r"Immich", timeout=10)
    yield server
    server.shutdown()
    server.server_close()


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

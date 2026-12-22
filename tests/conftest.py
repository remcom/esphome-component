import asyncio
from collections.abc import Callable, Iterator
import importlib.util
from pathlib import Path
import re
import socket
import subprocess
import sys
import threading
import time
from types import ModuleType

from pymodbus.client import ModbusTcpClient
import pytest

REPO_ROOT = Path(__file__).resolve().parent.parent
ANSI = re.compile(r"\x1b\[[0-9;]*m")


def pytest_addoption(parser: pytest.Parser) -> None:
    parser.addoption("--device-ip", default=None, help="Device IP address")
    parser.addoption(
        "--device-port", default=502, type=int, help="Modbus TCP port (default 502)"
    )
    parser.addoption(
        "--allow-writes",
        action="store_true",
        default=False,
        help="Run tests that send power-limit commands. On a device with write-back "
        "configured these reach the real inverter.",
    )
    parser.addoption(
        "--aqara-fp2-build-dir",
        default=None,
        help="ESPHome build directory holding the aqara_fp2 host builds "
        "(tests/components/aqara_fp2/.esphome/build) for the aqara_fp2 integration tests",
    )
    parser.addoption(
        "--thermia-itec-eco-build-dir",
        default=None,
        help="ESPHome build directory holding the thermia_itec_eco host build "
        "(tests/components/thermia_itec_eco/.esphome/build) for the thermia_itec_eco "
        "integration tests",
    )
    parser.addoption(
        "--host-builds",
        action="store_true",
        default=False,
        help="Run the test_host_build.py tests, which start the host builds of their "
        "tests/components/<name>/*.host.yaml configs (compile those first)",
    )


class HostProgram:
    """A running host build of a test config; keeps its log."""

    def __init__(self, component: str, device: str) -> None:
        build = REPO_ROOT / "tests" / "components" / component / ".esphome" / "build"
        binary = build / device / ".pioenvs" / device / "program"
        assert binary.is_file(), f"{binary} not built"
        self.log: list[str] = []
        self._log_changed = threading.Condition()
        self.proc = subprocess.Popen(
            [str(binary)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            errors="replace",
        )
        threading.Thread(target=self._read_log, daemon=True).start()

    def _read_log(self) -> None:
        for line in self.proc.stdout:
            with self._log_changed:
                self.log.append(ANSI.sub("", line.rstrip()))
                self._log_changed.notify_all()

    def close(self) -> None:
        self.proc.terminate()
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()

    def count_log(self, pattern: str) -> int:
        return sum(1 for line in self.log if re.search(pattern, line))

    def wait_log(self, pattern: str, timeout: float = 5.0, start: int = 0) -> None:
        """Wait for a log line matching `pattern`, looking from line `start` on."""
        deadline = time.monotonic() + timeout
        with self._log_changed:
            while not any(re.search(pattern, line) for line in self.log[start:]):
                remaining = deadline - time.monotonic()
                if remaining <= 0 or self.proc.poll() is not None:
                    tail = "\n".join(self.log[-30:])
                    pytest.fail(f"no log line matching {pattern!r}; log ends:\n{tail}")
                self._log_changed.wait(remaining)


@pytest.fixture
def start_host_program(
    request: pytest.FixtureRequest,
) -> Iterator[Callable[[str, str], HostProgram]]:
    """Start the host build of `component` called `device` (esphome.name); stopped after the test."""
    if not request.config.getoption("--host-builds"):
        pytest.skip("--host-builds not provided")
    programs: list[HostProgram] = []

    def start(component: str, device: str) -> HostProgram:
        programs.append(HostProgram(component, device))
        return programs[-1]

    yield start
    for program in programs:
        program.close()


class FakeI2C:
    """Test side of tests/fake_components/fake_i2c: answers the program's I2C transactions.

    `handler(address, written, read_length)` returns the bytes read, or None for no acknowledge.
    """

    def __init__(
        self, path: str, handler: Callable[[int, bytes, int], bytes | None]
    ) -> None:
        self._path = Path(path)
        self._path.unlink(missing_ok=True)
        self._handler = handler
        self._server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self._server.bind(path)
        self._server.listen(1)
        threading.Thread(target=self._serve, daemon=True).start()

    def _serve(self) -> None:
        try:
            conn, _ = self._server.accept()
        except OSError:
            return  # closed before a program connected
        with conn, conn.makefile("rwb") as stream:
            while len(header := stream.read(5)) == 5:
                written = stream.read(int.from_bytes(header[1:3], "big"))
                read_length = int.from_bytes(header[3:5], "big")
                answer = self._handler(header[0], written, read_length)
                if answer is None:
                    stream.write(b"\x02")  # i2c::ERROR_NOT_ACKNOWLEDGED
                else:
                    assert len(answer) == read_length
                    stream.write(b"\x00" + answer)
                stream.flush()

    def close(self) -> None:
        self._server.close()
        self._path.unlink(missing_ok=True)


@pytest.fixture
def fake_i2c() -> Iterator[Callable[..., FakeI2C]]:
    buses: list[FakeI2C] = []

    def start(path: str, handler: Callable[[int, bytes, int], bytes | None]) -> FakeI2C:
        buses.append(FakeI2C(path, handler))
        return buses[-1]

    yield start
    for bus in buses:
        bus.close()


@pytest.fixture
def press_button() -> Callable[[int, str], None]:
    """Press the button called `name` over the native API on `port`."""

    async def press(port: int, name: str) -> None:
        # Only the host build tests need it
        from aioesphomeapi import APIClient

        client = APIClient("127.0.0.1", port, None)
        await client.connect(login=True)
        try:
            entities, _ = await client.list_entities_services()
            client.button_command(next(e.key for e in entities if e.name == name))
            # Fire-and-forget: give the device time to handle it before closing
            await asyncio.sleep(0.2)
        finally:
            await client.disconnect()

    return lambda port, name: asyncio.run(press(port, name))


@pytest.fixture(scope="module")
def client(request: pytest.FixtureRequest) -> ModbusTcpClient:
    ip = request.config.getoption("--device-ip")
    if ip is None:
        pytest.skip("--device-ip not provided")
    port = request.config.getoption("--device-port")
    c = ModbusTcpClient(ip, port=port)
    if not c.connect():
        pytest.fail(f"Cannot connect to Modbus TCP server at {ip}:{port}")
    yield c
    c.close()


@pytest.fixture
def raw_request(
    client: ModbusTcpClient, request: pytest.FixtureRequest
) -> Callable[..., bytes]:
    """Send a raw Modbus TCP frame on a fresh connection; returns the reply bytes.

    For malformed requests that pymodbus refuses to build. Returns b"" when the
    server closes the connection without replying.
    """
    ip = request.config.getoption("--device-ip")
    port = request.config.getoption("--device-port")

    def send(frame: bytes, timeout: float = 2.0) -> bytes:
        with socket.create_connection((ip, port), timeout=timeout) as sock:
            sock.sendall(frame)
            try:
                return sock.recv(512)
            except (ConnectionResetError, TimeoutError):
                return b""

    return send


@pytest.fixture
def allow_writes(request: pytest.FixtureRequest) -> None:
    if not request.config.getoption("--allow-writes"):
        pytest.skip("sends power-limit commands; pass --allow-writes to run")


def _load_component(name: str) -> ModuleType:
    """Import components/<name>/__init__.py without needing it on sys.path.

    The package is registered in sys.modules, so its platform modules (which use relative
    imports) can then be loaded with importlib.import_module(f"components.{name}.<platform>").
    """
    directory = REPO_ROOT / "components" / name
    spec = importlib.util.spec_from_file_location(
        f"components.{name}",
        directory / "__init__.py",
        submodule_search_locations=[str(directory)],
    )
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


@pytest.fixture
def load_component() -> Callable[[str], ModuleType]:
    return _load_component

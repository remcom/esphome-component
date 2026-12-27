# ESPHome components

A collection of [ESPHome](https://esphome.io) external components, all served from this single repository.

| Component | What it does | Docs |
|-----------|--------------|------|
| `aqara_fp2` | Runs ESPHome on an Aqara FP2 mmWave presence sensor: presence, motion, zones and live target positions | [docs/aqara_fp2.md](docs/aqara_fp2.md) |
| `grid_meter` | Serves DSMR P1 smart meter data as a Carlo Gavazzi EM24 over Modbus TCP, so a Victron Cerbo GX can use it as a grid meter | [docs/grid_meter.md](docs/grid_meter.md) |
| `immich` | Shows a slideshow of photos from an Immich album on a display, for example as a screensaver | [docs/immich.md](docs/immich.md) |
| `respeaker_lite` | XMOS audio processor of the Seeed ReSpeaker Lite: firmware update over I2C, mic mute state, speaker mute; with an [example voice satellite config](examples/respeaker_lite) | [docs/respeaker_lite.md](docs/respeaker_lite.md) |
| `shelly_ht_gen3` | Shelly H&T Gen3: segment e-paper (temperature, humidity, clock, battery, icons) with partial refresh across deep sleep, battery measurement, OTA screens; a reworked version of oxynatOr's components | [docs/shelly_ht_gen3.md](docs/shelly_ht_gen3.md) |
| `thermia_itec_eco` | Reads a Thermia iTec Eco heat pump from its internal RS485 bus, and can act as its room sensor (room temperature, setpoint, hot water top-up) | [docs/thermia_itec_eco.md](docs/thermia_itec_eco.md) |
| `sunspec` | Runs a SunSpec Modbus TCP server for a solar inverter (Models 1, 101/103, 120, 123) with power-limit write-back | [docs/sunspec.md](docs/sunspec.md) |

How `grid_meter` and `sunspec` fit in a Victron system:

```mermaid
flowchart LR
  P1[DSMR P1 smart meter] -->|P1 port| GM[ESP with grid_meter]
  PV[Solar inverter] <-->|RS485 Modbus| SS[ESP with sunspec]
  GM -->|EM24 over Modbus TCP| GX[Victron Cerbo GX]
  SS -->|SunSpec Modbus TCP: power, energy| GX
  GX -->|power limit| SS
```

These components were previously published as separate repositories:
[victron-grid-meter-esphome](https://github.com/remcom/victron-grid-meter-esphome) and
[sunspec-esphome](https://github.com/remcom/sunspec-esphome).

## Installation

Reference this repository from `external_components` and list only the components you need:

```yaml
external_components:
  - source:
      type: git
      url: https://github.com/remcom/esphome-component
      ref: 2026.12.1
    refresh: 1d
    components:
      - aqara_fp2
      - grid_meter
      - immich
      - respeaker_lite
      - shelly_ht_gen3
      - sunspec
      - thermia_itec_eco
```

Then configure each component as described in its documentation, or start from a complete device
configuration in [`examples/`](examples). `ref` pins a [release](https://github.com/remcom/esphome-component/releases);
what changed is in [CHANGELOG.md](CHANGELOG.md). Use `ref: main` for the latest development version.

### Migrating from the old repositories

Only the `url` (and for `sunspec`, the `ref`) changes; component names and configuration keys are the same:

```yaml
# before
url: https://github.com/remcom/sunspec-esphome
ref: master
# after
url: https://github.com/remcom/esphome-component
ref: 2026.12.1
```

## Repository layout

```
components/<name>/         # ESPHome component: __init__.py (schema + codegen), .h/.cpp (runtime)
docs/<name>.md             # User documentation per component
examples/<name>/           # Ready-to-use device configurations
firmware/<name>/           # Third-party firmware a component flashes (with source and checksum)
tests/<name>/              # Schema tests (no hardware) and integration tests (live device or host build)
tests/components/<name>/   # Compile-test configurations per platform
tests/fake_components/     # Test-only components for host builds (I2C bus and ADC played by the test)
tests/conftest.py          # Shared pytest options and fixtures (Modbus TCP client, host programs, fake I2C)
```

## Requirements

ESPHome 2026.12.0 or newer. CI compiles every component for the platforms below, and for the host platform:

| Component | Made for | ESP32 (ESP-IDF, Arduino) | ESP8266 | RP2040 (Pico W) |
|-----------|----------|:---:|:---:|:---:|
| `aqara_fp2` | Aqara FP2 (ESP32) | ✓ | – | – |
| `grid_meter` | Any board with a DSMR P1 reader and a network connection | ✓ | ✓ | ✓ |
| `immich` | Boards with a display | ✓ | – | – |
| `respeaker_lite` | Seeed ReSpeaker Lite with XIAO ESP32-S3 | ✓ | – | – |
| `shelly_ht_gen3` | Shelly H&T Gen3 (ESP32-C3) | ✓ | – | – |
| `sunspec` | Any board with a network connection that reads the inverter | ✓ | ✓ | ✓ |
| `thermia_itec_eco` | ESP32 with an RS485 transceiver | ✓ | – | – |

A weekly run also tests the components on ESPHome's beta and dev versions.

## Running tests

```bash
pip install -r requirements.txt

# Lint and format (ruff, clang-format; same versions as ESPHome)
pre-commit run --all-files

# Static analysis with ESPHome's .clang-tidy (builds the host test configs for a compile database)
script/clang-tidy.sh

# Schema tests for all components (no hardware required)
pytest -k schema -v

# Compile a test configuration
esphome compile tests/components/<component>/test.esp32-idf.yaml

# Integration tests against a flashed device
pytest tests/<component>/ --device-ip=<DEVICE_IP> [--device-port=502] -v

# Integration tests that start a host build themselves (compile the configs they name first)
pytest tests/*/test_host_build.py --host-builds -v
```

The integration tests can also run against a host build instead of hardware; see the component docs. CI
(`.github/workflows/ci.yml`) runs all of the above, including the integration tests against host builds.

## Contributing

Bug reports and reports of what works on your hardware are welcome as
[issues](https://github.com/remcom/esphome-component/issues/new/choose). See [CONTRIBUTING.md](CONTRIBUTING.md)
before opening a pull request, and [SECURITY.md](SECURITY.md) for security problems.

## License

Licensed the same way as ESPHome itself: the C++ runtime code (`.c`, `.cpp`, `.h`, `.hpp`, `.tcc`, `.ino`)
is published under the GPLv3, and the Python code and everything else under the MIT license.
See [LICENSE](LICENSE) for details.

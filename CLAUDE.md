# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

A monorepo of ESPHome external components. Each component lives in `components/<name>/` and is consumed via `external_components` pointing at this repository. Components are standalone: they must not depend on each other or on shared code in this repo. User-facing documentation per component is in `docs/<name>.md`; keep it in sync when changing a component's config schema or behaviour.

| Component | Summary |
|-----------|---------|
| `aqara_fp2` | Aqara FP2 mmWave presence sensor: radar over UART (presence, motion, zones, target positions) plus its I2C accelerometer |
| `grid_meter` | Emulates a Carlo Gavazzi EM24 Ethernet meter over Modbus TCP so a Victron Cerbo GX can use a DSMR P1 smart meter as a grid meter |
| `immich` | Slideshow of random photos from an Immich album, loaded into an `online_image` |
| `respeaker_lite` | XMOS XU316 of the Seeed ReSpeaker Lite over I2C: firmware DFU, mic mute state, speaker mute; example voice satellite in `examples/respeaker_lite/` |
| `shelly_ht_gen3` | Shelly H&T Gen3: UC8119 segment e-paper over I2C (temperature, humidity, clock, icons), battery measurement, deep sleep support |
| `sunspec` | SunSpec Modbus TCP server for a solar inverter, with power-limit write-back over RS485 Modbus |
| `thermia_itec_eco` | Thermia iTec Eco heat pump: passive decoder of its internal RS485 bus, optional Modbus room sensor emulation (room temperature, setpoint request, hot water top-up) |

## Repository Structure

```
components/
  aqara_fp2/         # __init__.py, aqara_fp2.h/.cpp, fp2_accel.h/.cpp, entity platforms
  grid_meter/        # __init__.py, grid_meter.h, grid_meter.cpp
  immich/            # __init__.py, immich.h, immich.cpp
  respeaker_lite/    # __init__.py, respeaker_lite.h/.cpp, binary_sensor.py, text_sensor.py
  shelly_ht_gen3/    # __init__.py, shelly_ht_gen3.h/.cpp (hub), uc8119.h/.cpp (panel), seg7_font.h, entity platforms
  sunspec/           # __init__.py, sunspec.h, sunspec.cpp
  thermia_itec_eco/  # __init__.py, thermia_itec_eco.h/.cpp, entity platforms
firmware/
  respeaker_lite/    # Seeed's XMOS firmware .bin + README (source, md5)
docs/
  aqara_fp2.md
  grid_meter.md
  immich.md
  respeaker_lite.md
  shelly_ht_gen3.md
  sunspec.md
  thermia_itec_eco.md
examples/
  <name>/            # one complete device config per component
  respeaker_lite/    # respeaker-lite-base.yaml (remote package), respeaker-lite.yaml (device config)
  shelly_ht_gen3/    # also HTG3-stock.csv, the device's partition table
tests/
  conftest.py        # --device-ip / --device-port / --allow-writes / --host-builds, `client`, `raw_request`, `load_component`, `start_host_program`, `fake_i2c`, `press_button` fixtures
  fake_components/   # test-only: fake_i2c (I2C bus played by the test over a Unix socket), fake_adc, fake_time (clock set from YAML)
  aqara_fp2/         # test_schema.py, test_aqara_fp2.py (fake radar on a pseudo-terminal)
  grid_meter/        # test_schema.py, test_grid_meter.py, test_watchdog.py, test_preseeded.py (start their host build themselves), test_host_build.py (one dead phase)
  immich/            # test_schema.py, test_host_build.py (fake Immich server)
  respeaker_lite/    # test_schema.py, test_host_build.py (fake XMOS)
  shelly_ht_gen3/    # test_schema.py, test_host_build.py (fake panel)
  sunspec/           # test_schema.py, test_sunspec.py, test_host_build.py (fake inverter on a pseudo-terminal)
  thermia_itec_eco/  # test_schema.py, test_thermia_itec_eco.py (fake bus on a pseudo-terminal + native API), itec_eco5_capture.log
  components/        # ESPHome compile-test configs (ESPHome's tests/components layout)
    common/          # per-platform base: esp32-idf, esp32-ard, esp8266-ard, rp2040-ard, host
    <name>/          # common.yaml + test[-variant].<platform>.yaml
script/clang-tidy.sh       # clang-tidy over the host builds of tests/components/*/test*.host.yaml
script/check-examples.sh   # esphome config (or compile) of examples/ against this checkout
script/set-release.sh      # points the ref in README, docs and examples at a release tag
script/draw-images.py      # draws docs/images/*.svg from seg7_font.h and the FP2 example; rerun after changing those
CHANGELOG.md               # user-facing changes per release
.github/dependabot.yml     # weekly updates of actions and Python packages (clang-tidy only by hand, with ESPHome)
.github/workflows/ci.yml   # lint, clang-tidy, schema tests, example check, compile matrix, host integration tests
.github/workflows/esphome-next.yml  # weekly: ci.yml on ESPHome beta and dev (`workflow_call`), result in an issue labelled `esphome-next`
.github/ISSUE_TEMPLATE/    # issue forms; a new component goes in the dropdown of bug.yml and hardware_report.yml
```

### Adding a new component

1. `components/<name>/` with `__init__.py`, `<name>.h`, `<name>.cpp`
2. `docs/<name>.md` with installation, configuration and limitations
3. `tests/<name>/test_schema.py` (no hardware) and, where useful, an integration test using the shared `client` fixture
4. `tests/components/<name>/common.yaml` and a `test.<platform>.yaml` per platform (CI compiles every `tests/components/*/test*.yaml` automatically)
5. `examples/<name>/<device>.yaml` (`script/check-examples.sh` picks it up; it needs exactly one `  - source: github://remcom/esphome-component@<ref>` line)
6. Add a row to the component tables in `README.md` (also under Requirements) and this file, and the name to the issue forms

### CI

`main` requires only `CI passed`, which checks the results of all jobs; add a new job to its `needs`. Pull requests that change only documentation skip the compiling jobs (`changes` job). Actions are pinned to a commit SHA with the version in a comment, which Dependabot updates. PRs are squash-merged.

### Releases

Every user-visible change gets a line in `CHANGELOG.md`, in the section of the next release. README, docs and examples pin the release tag, not `main`: run `script/set-release.sh <version>` before tagging, and tag the commit that contains the result. Options documented there must exist in that tag.

## Running Tests

```bash
pip install -r requirements.txt
pre-commit run --all-files                                      # ruff + clang-format (ESPHome's versions)
script/clang-tidy.sh                                            # clang-tidy with ESPHome's .clang-tidy (uses host builds)
pytest -k schema -v                                             # all schema tests, no hardware
esphome compile tests/components/<name>/test.esp32-idf.yaml     # compile test
pytest tests/<component>/ --device-ip=<DEVICE_IP> -v            # integration tests against a flashed device
pytest tests/*/test_host_build.py --host-builds -v              # tests that start their (already compiled) host build
```

Integration tests can also run against host builds (`test.host.yaml` for grid_meter on port 5020, `test-number.host.yaml` for sunspec on port 5021) — see the docs of each component. The aqara_fp2 integration test starts its host builds itself (`--aqara-fp2-build-dir=tests/components/aqara_fp2/.esphome/build`; it needs `test.host.yaml`, `test-location-off.host.yaml`, `test-fall.host.yaml` and `test-sleep.host.yaml` built) and plays the radar on a pseudo-terminal linked at `/tmp/aqara-fp2-radar`. The thermia_itec_eco integration test likewise starts its host builds (`test.host.yaml` and `test-homeassistant.host.yaml`; `--thermia-itec-eco-build-dir=tests/components/thermia_itec_eco/.esphome/build`), plays the bus on a pseudo-terminal linked at `/tmp/thermia-itec-eco-bus` and drives the controls over the native API (port 6063, `aioesphomeapi`). The `test_host_build.py` tests find their host build by component and device name (`start_host_program`); configs with `fake_i2c` set `i2c: []` so they also run on macOS, and `millis()` in a host build does not start at 0. sunspec tests that write power limits are skipped unless `--allow-writes` is passed (on real hardware they limit the inverter).

pytest runs with `--import-mode=importlib` (see `pyproject.toml`) because each component has its own `test_schema.py`; schema tests load a component with the `load_component` fixture.

Minimum ESPHome version is 2026.12.0 for every component (`cv.require_esphome_version` in every schema; CI compiles the host configs on it; a config that needs a newer release starts with an `# esphome>=X` line, which `script/needs-newer-esphome.sh` uses to skip it in the compile matrix, the minimum-version job and `script/clang-tidy.sh`). 2026.12 helpers in use: `get_log_name()`, `sensor_schema(kind=...)` presets, `setup_output_pin()` / `pulse_pin()`, `uart.new_uart_component()` / `i2c.new_i2c_component()` (not for the `aqara_fp2` hub, whose zones must exist before the first `await`), `fv.get_declaring_config()`, the non-blocking `http_request` API in `immich`, `socket.consume_sockets()` and `IPV4_ALLOW_SCHEMA` / `Ipv4Allow` (`grid_meter`, `sunspec`), `SensorWithDedup` / `PUBLISH_STATE` / `setup_check()` / `read_available()` (`aqara_fp2`), `status_comm_result()` (`respeaker_lite`, `shelly_ht_gen3`), `register_apply_action` (`immich`, `respeaker_lite`), the byte helpers (`put_be16`, `encode_uint16`, `encode_uint12`, …), `LazyCallbackManager` and `ESPHOME_LOG_TAG` (every component). Lint tooling matches ESPHome's: clang-format and ruff in `.pre-commit-config.yaml`, clang-tidy in `requirements.txt`, `.clang-tidy` copied from ESPHome; bump them together with ESPHome. `requirements.txt` pins the version used for development and CI.

## Licensing

Same dual license as ESPHome (see `LICENSE`): C/C++ files (`.c`, `.cpp`, `.h`, `.hpp`, `.tcc`, `.ino`) are GPLv3, Python and everything else is MIT. Code ported from MIT projects keeps their notice (`shelly_ht_gen3`: oxynatOr's MIT text in `docs/shelly_ht_gen3.md`, pointer in the headers). Exception: third-party binaries in `firmware/` (Seeed's XMOS firmware for `respeaker_lite`, see `firmware/respeaker_lite/README.md`) keep their authors' terms.

## ESPHome Component Standards

Follow https://github.com/esphome/esphome/blob/dev/AGENTS.md. Key rules for all components:

### Python (`__init__.py`)

- Metadata constants in alphabetical order: `AUTO_LOAD`, `CODEOWNERS = ["@remcom"]`, `DEPENDENCIES`, `DOMAIN = "<name>"`, `MULTI_CONF`.
- Import constants from `esphome.const` where they exist; define local `CONF_*` strings only when no matching constant exists.
- Declare `DEPENDENCIES = [...]` for always-required components. Optional components (used only when configured) must NOT be listed — that would force-load them unconditionally. Code using an optional component goes behind a `cg.add_define()` emitted only when it is configured.
- Use `cv.All(schema, validator_fn)` for cross-field validation, `cv.Inclusive` for all-or-none groups, `cv.has_at_most_one_key` for mutually exclusive keys.
- Strings packed into registers: ASCII only and `cv.Length(max=N)` matching the register count.
- Required + invariant fields → constructor parameters via `cg.new_Pvariable()`, not setters.
- Type-hint all signatures, test functions and fixtures included (`ConfigType` from `esphome.types`); use `if (x := config.get(KEY)) is not None:` for optional keys.
- Automations: `automation.validate_automation({})` + `automation.build_callback_automation(...)`, no `Trigger` subclass.
- Optional child entities of a hub: `sensor.sub_sensors(config)` (or `sub_binary_sensors`, `sub_text_sensors`, `sub_switches`, `sub_buttons`; `parent=hub` for `Parented<T>` entities), one call per key: `await sensors(CONF_X, hub.set_x_sensor)`. Setters that also take an index stay explicit loops.
- `FINAL_VALIDATE_SCHEMA` functions return `None` and raise `cv.Invalid` on errors.

### C++

- **`this->` prefix**: All class member access must use `this->member_`.
- **Namespace**: C++17 nested style — `namespace esphome::<name> {` / `}  // namespace esphome::<name>`.
- **Naming**: protected/private members and methods end with `_`.
- **`dump_config()`**: Every component must implement `void dump_config() override`; don't check `is_failed()` there (core logs it).
- **Constants**: `static constexpr` / `constexpr` over `static const`.
- **Casts**: `static_cast<>` / `reinterpret_cast<>` — no C-style casts.
- **No VLAs**: Use fixed-size arrays sized to the known maximum.
- **TAG in `.cpp`**: `static const char *const TAG` belongs in the `.cpp` file only.
- **Sockets**: use ESPHome's `socket` component (`socket::socket_ip_loop_monitored()`, `accept_loop_monitored()`), never raw POSIX calls. When `ready()` returns true, read/accept until the call would block. Check return values of `setblocking()`, `setsockopt()`, `bind()`, `listen()`, `write()`. Never block the loop waiting for a send buffer.
- **Time**: use `App.get_loop_component_start_time()` in `loop()`, not `millis()`; `set_interval()` for periodic work ≥ 500 ms.
- **Failures**: `mark_failed(LOG_STR("reason"))` in `setup()` only, without an `ESP_LOGE` of the same reason; runtime problems use `status_set_warning()` / `status_clear_warning()`.
- **Callbacks**: `template<typename F> void add_on_x_callback(F &&cb)` — never `std::function` in the signature.
- **Blank line between function definitions.**
- Formatting is enforced by clang-format (`.clang-format`, ESPHome's) via pre-commit; `script/clang-tidy.sh` runs ESPHome's `.clang-tidy` (static class methods have no trailing `_`; round with `std::lround`, not `+ 0.5`).

### Platform support

`grid_meter` and `sunspec` use ESPHome's `socket` component, so they are not tied to ESP32. CI compile-tests them on ESP32 (ESP-IDF and Arduino), ESP8266, RP2040 (Pico W) and host. `aqara_fp2` targets the FP2's ESP32 and is compile-tested on ESP32 (ESP-IDF and Arduino) and host (radar only: host I2C is Linux-only, and the host UART cannot run 890000 baud, so the baud-rate check is skipped on host). `respeaker_lite` is compile-tested on ESP32 (ESP-IDF and Arduino) and host (`test.host.yaml` is `# linux-only`, host I2C). `shelly_ht_gen3` targets the H&T's ESP32-C3 and is compile-tested on ESP32 (ESP-IDF and Arduino) and host (`test.host.yaml` is `# linux-only`, host I2C). `thermia_itec_eco` is compile-tested on ESP32 (ESP-IDF and Arduino) and host; the transceiver direction pin is the UART's `flow_control_pin` (ESP32 only). `immich` is compile-tested on ESP32 (ESP-IDF and Arduino) and host (`display: []` satisfies `image:` without a display). `respeaker_lite` and `shelly_ht_gen3` also have a `test-fake-bus.host.yaml` that builds on macOS.

---

## Component: `grid_meter`

Emulates a Carlo Gavazzi EM24 Ethernet energy meter over Modbus TCP (port 502), so a Victron Cerbo GX can treat a Dutch DSMR P1 smart meter connected to an ESP as a grid energy meter.

### How it works

`GridMeterComponent` (a standard ESPHome `Component`) runs a non-blocking Modbus TCP server in `loop()`:
1. Sensor state callbacks set `registers_dirty_`; when set, `refresh_sensors_()` rebuilds `registers_[]` — a dense `uint16_t[80]` array covering EM24 addresses `0x0000–0x004F` (event-driven, not every loop)
2. A stale-data watchdog refuses Modbus service until every configured phase has a valid power reading and whenever one of them gets none within `data_timeout` (default 30 s), so the Cerbo marks the meter offline instead of using placeholder or frozen values. While suspended the component has a warning status. Only the power sensors' callbacks (`on_power_state_()`, both import and export of that phase non-NaN) refresh `last_valid_power_ms_`; voltage/current/energy publishes must not hide a frozen power feed (`tests/grid_meter/test_watchdog.py`, `test-watchdog.host.yaml`, port 5022; a dead phase next to a live one: `test_host_build.py`, `test-stale.host.yaml`, port 5025).
3. Accepts/reads/processes client connections (up to 2 simultaneous, `TCP_NODELAY`); with `allowed_ips`, `socket::Ipv4Allow::admit()` closes other peers right after accept

Sensors: eight required references (L1 + energy totals, constructor parameters) plus optional per-phase L2/L3 groups (`set_phase_sensors()`, enforced all-or-none via `cv.Inclusive`). Configuring L2/L3 switches `PhaseConfig` (0x1002) from 3 (1P) to 0 (3P.n).

`frequency` (optional) feeds register 0x0033 (hold-on-NaN, 50.0 Hz until the first reading). Binary sensors `client_connected` and `data_valid` are published by `publish_status_()` at every exit of `loop()`, through `Deduplicator`s.

Sparse EM24 registers outside the dense range (`0x0302`, `0x0304`, `0x1002`, `0xa000`, `0xa100`, serial at `0x5000–0x5006`) are handled in `get_register_()`.

### Key protocol details

- **Why EM24, not ET112:** Victron's `dbus-modbus-client` only recognises EM24 model IDs (1648–1653) over TCP; ET112 IDs only work via RS485.
- **Word order:** All int32 values use `Reg_s32l` (little-endian word order — low word at lower address). The pymodbus client in tests reconstructs them big-endian — see `read_int32()` in `tests/grid_meter/test_grid_meter.py`.
- **FC06/FC16 writes** are accepted as no-ops (required for Cerbo init sequence).
- **hold-on-NaN:** Voltage, current, and energy counters use shadow registers that retain the last valid value when the sensor reports NaN. Power is zeroed on NaN instead (instantaneous value; the watchdog handles prolonged loss).
- **Power sign:** net power = `power_import - power_export`; positive = importing from grid.
- **Current:** always stored as positive magnitude regardless of power direction.

### ESPHome integration

`__init__.py` declares the eight L1/energy sensor keys as `cv.Required` and passes them (plus `port`) as constructor arguments via `cg.new_Pvariable()`. Optional keys: `frequency`, per-phase L2/L3 sensor groups, `serial_number` (ASCII, ≤14 chars, Reg_text at 0x5000), `data_timeout` (0 disables the watchdog), `allowed_ips` (`socket.IPV4_ALLOW_SCHEMA` / `socket.add_ipv4_allow()`; C++ guarded by `USE_SOCKET_IPV4_ALLOW`). The schema registers the sockets with `socket.consume_sockets()` (`MAX_CLIENTS` = 2 TCP + 1 TCP_LISTEN, keep in sync with `grid_meter.h`), so ESP32/RP2 size their lwIP pools for them (`test.rp2040-ard.yaml` adds `api` + `ota`).

---

## Component: `sunspec`

Runs a SunSpec Modbus TCP server (port 502). It reads live inverter data from existing ESPHome sensors and serves it to SunSpec-compatible energy managers (Victron, SolarEdge, Fronius, etc.). It also accepts power limit commands and relays them back to the inverter over RS485 Modbus. Built for a Solis single-phase inverter bridged via an ESP32 running ESP-IDF.

### SunSpec register layout

| Range      | Model | Content                                               |
|------------|-------|-------------------------------------------------------|
| 40000–40069 | 1    | Common block (manufacturer, model, serial, version)   |
| 40070–40121 | 101/103 | Inverter, single or three phase per `phases` config (power, voltage, current, freq, temp, energy, DC values, state) |
| 40122–40149 | 120  | Nameplate (DER type, rated power)                     |
| 40150–40175 | 123  | Controls (WMaxLimPct @ 40155 with SF=-2, WMaxLimPct_RvrtTms @ 40157, WMaxLim_Ena @ 40159) |
| 40176–40177 | —    | End model (ID 0xFFFF, length 0)                       |

With `strings:` (`USE_SUNSPEC_STRINGS` = the most strings of any instance, sizes `registers_`), model 160 (10 + 20 per string) starts at 40176 and the end model moves behind it; `reg_count_` is what an instance serves. `update_string_()` rewrites one string on each sensor update and from the 1 s stale scan.

Writes (FC06/FC16) are accepted only in the Model 123 control window 40152–40172; scale factors (40173–40175) are read-only. Values are range-checked (`is_valid_control_value()`: WMaxLimPct ≤ 10000, enable flags 0/1) and an FC16 with any invalid value writes nothing (exception 0x03). Commands the bridge cannot carry out are invalid too: `Conn` = 0, `OutPFSet_Ena` = 1, `VArPct_Ena` = 1. Requests for any unit ID are served (SunSpec clients like Victron probe various unit IDs during discovery — rejecting mismatches broke Cerbo GX detection); the configured `address` is only reported in the Model 1 DA register. Sensors that stop updating for `stale_timeout` (default 5 min) are reported as "not implemented" (0x8000 for int16, 0xFFFF for uint16) and the inverter state falls back to Off.

Register updates are event-driven: `add_on_state_callback` on each sensor patches only that sensor's register slot(s) via `update_slot_()`; `loop()` only handles TCP traffic and the revert timer, and a 1 s `set_interval` runs the stale scan. The component supports `MULTI_CONF` (multiple instances, each on a unique port, also distinct from a `grid_meter` port — enforced by `FINAL_VALIDATE_SCHEMA`). Each instance registers its sockets with `socket.consume_sockets()` (`max_connections` TCP + 1 TCP_LISTEN), so ESP32/RP2 size their lwIP pools for them (`test.rp2040-ard.yaml` adds `api` + `ota`). Optional `allowed_ips` (`socket.IPV4_ALLOW_SCHEMA` / `socket.add_ipv4_allow()`, `socket::Ipv4Allow::admit()` after accept, guarded by `USE_SOCKET_IPV4_ALLOW`).

Optional `apparent_power`, `reactive_power`, `power_factor` (served in %, SF -2) and `fault` (a binary sensor; `St` = 7 unless power is stale, `USE_SUNSPEC_FAULT`). `fault` uses `add_full_state_callback()`: a binary sensor's `add_on_state_callback()` skips its first state. Entities: `sensor` `power_limit` / `connected_clients`, `binary_sensor` `limiting` / `limit_mismatch` (`sunspec_id`).

Power registers (W, DCW, WRtg) share one scale factor computed from `rated_power` in Python (`power_scale_factor()`: smallest SF in 0..2 keeping 1.5× rated power within int16).

String fields use big-endian uint16 register pairs (2 chars per register):
- Manufacturer, model, serial: 16 registers = 32 chars max
- Version, options: 8 registers = 16 chars max

### Power limit write-back

`WMaxLimPct` is stored with scale factor -2 (raw 10000 = 100.00 %). Three mechanisms; the `on_power_limit` trigger always fires, plus at most one write-back path (`cv.has_at_most_one_key`). Write-back code is compiled only when configured (`USE_SUNSPEC_POWER_LIMIT_NUMBER` / `USE_SUNSPEC_MODBUS_CONTROLLER` defines), so trigger-only configs need neither `number` nor `modbus_controller`.

Write-back runs only when the limit changes (`applied_limit_`); an unchanged limit is re-forwarded at most every 5 minutes (`LIMIT_REFRESH_MS`). `WMaxLimPct_RvrtTms` (seconds, 0/0xFFFF = off) disables the limit when no new limit command arrives in time; every limit write restarts it. While the register was never written (0xFFFF), `default_revert_timeout` applies (default 0 = off); an explicit 0 means no revert. `restore_full_power_after` (optional) writes full power that long after boot unless a limit command came first.

`power_limit_feedback` (`USE_SUNSPEC_LIMIT_FEEDBACK`): `check_limit_feedback_()` (every second) compares a sensor with the limit the inverter reports to `requested_limit_`, once that is older than `power_limit_feedback_delay`; > 1 % apart sets the component's only warning and `limit_mismatch`. It never writes. Reported values ≥ 100 count as full power (Solis: 110).

**Via number entity (recommended):**
- `WMaxLim_Ena = 1`: sets number entity to the limit percentage (0–100)
- `WMaxLim_Ena = 0`: sets number entity to `110` (maps to unlimited)
- A `NumberCall` outside `min_value`/`max_value` is dropped with only a warning, so `FINAL_VALIDATE_SCHEMA` requires the number's declaring config (`fv.get_declaring_config()`) to have `min_value` ≤ 0 and `max_value` ≥ 110 when it sets them

**Via direct Modbus register write (legacy; `modbus_controller_id` and `power_limit_register` must appear together):**
- `WMaxLim_Ena = 1`: writes the limit percentage × `power_limit_multiply` (rounded; Solis 3051 needs 100) to `power_limit_register`
- `WMaxLim_Ena = 0`: writes 100 × `power_limit_multiply` to restore full power
- The write goes through the `LimitWriter` `ModbusClientDevice` on the controller's bus. A failed write is retried by `on_limit_write_failed_()` after 5 s, doubling up to `LIMIT_REFRESH_MS`, until one is acknowledged (`forward_power_limit_()`, without firing `on_power_limit`): after a revert timeout no further command may come.

**Via `on_power_limit` automation:** fires with `level` (float, 0–100 %) and `enabled` (bool).

---

## Component: `aqara_fp2`

Runs ESPHome on an Aqara FP2 mmWave presence sensor. `FP2Component` (`Component` + `UARTDevice`) speaks the radar coprocessor's framed UART protocol at 890000 baud; `FP2Accel` (`Component` + `I2CDevice`, address 0x27, sampled every 100 ms from a gated `loop()`) reads the on-board accelerometer. Ported from the `aqara-fp2` branch of the ESPHome fork, where the accelerometer was a separate `aqara_fp2_accel` component; here it is the optional `accel:` block, because components in this repo must not depend on each other.

### How it works

- Frames: `0x55 0x00 0x01 seq opcode len_h len_l hdr_chk payload crc16_l crc16_h` (CRC16/MODBUS over header + payload). Opcodes: RESPONSE 0x01, WRITE 0x02, ACK 0x03, READ 0x04, REPORT 0x05. Payload starts with a 16-bit attribute ID (`AttrId`) and a data-type tag.
- `ConfigState`: WAIT_HEARTBEAT → (heartbeat, `RADAR_SW_VERSION` report) → SENDING → DONE. The configuration is not queued: `build_config_command_(step)` generates step N (attributes, grids, map + sensitivity per zone, activation list, close/away per zone) when the previous write was ACKed. Nothing is sent before the first heartbeat.
- One WRITE in flight (`inflight_`), sent at most `MAX_SENDS` times (`ACK_TIMEOUT_MS` apart). A failed configuration write sets a warning and returns to WAIT_HEARTBEAT (never continue half-configured); a failed runtime write only sets a warning.
- ACKs and answers to radar queries are sent at once (`send_reply_()`), also while a write is in flight. The 8-slot queue holds only runtime writes (location report switch, sensitivity selects), which go before configuration steps.
- Watchdog: no valid frame for `radar_timeout` → warning, entities unknown, WAIT_HEARTBEAT. The radar's idle heartbeat interval is not confirmed on hardware, and a heartbeat in DONE is ignored. A restart shorter than `radar_timeout` is recognised by the radar's tilt query (0x0120), which it sends only at boot (the orientation, 0x0143, is asked every 36 s in the stock captures): in DONE and more than `RESTART_DETECT_MS` (5 s) after the configuration started it means a restart (`check_radar_restart_()`; not verified on hardware).
- `target_update_interval` limits position publishes: `targets_` holds the last report and `loop()` publishes a held-back one when the interval ends. A changed number of targets, `target_count` and `has_target` are published at once.
- Sensitivity selects (`presence_sensitivity`, `zone_<n>.sensitivity`): stored per entity, restored in `setup()` over the configured value; runtime writes go through the queue, and a write the radar does not acknowledge reverts to the confirmed value.
- Zone numbers (`number` platform, `x1`/`y1`/`x2`/`y2` per zone, `USE_NUMBER`): corners in grid cells 1–14 (0 = no zone), not mm, because the mapping of target coordinates to cells is unconfirmed (hansihe's notes contradict each other for corners, wall is open). `ZoneArea` is stored through the `x1` number and replaces the configured grid. `update_zone_area()` marks the zone `changed`; after `ZONE_SETTLE_MS` (1 s) `start_zone_update_()` reruns the zone steps of the configuration for the changed zones (`sending`), so a missing ACK is handled like a failed configuration. Stock-firmware captures show the same writes for a live zone edit. Zones without cells are left out of the activation list and have unknown states.
- Decoder: `loop()` reads the UART in chunks (`read_available()`), byte by byte into `handle_incoming_byte_()`. A gap of more than `RX_BYTE_TIMEOUT_MS` (50 ms) inside a frame resynchronizes. `LengthFrameReader` does not fit: it drops frames above 1024 bytes, but oversized reports (up to 2048) must still be ACKed. The CRC is computed while bytes arrive, so frames longer than `MAX_RX_PAYLOAD` are read to the end, CRC-checked and (reports) ACKed without being processed; a declared length above `MAX_RX_FRAME_PAYLOAD` (2048) is treated as a corrupt header and resynchronizes at once.
- Location report switch: published optimistically. `location_reporting_confirmed_` holds the last state the radar ACKed; a dropped or unacknowledged write reverts to it (`revert_location_reporting_()`), clearing location entities when that state is off. While location reporting is off, targets, `target_count` and `has_target` are unknown, also across (re)configuration; with it on, configuration starts them at 0 / OFF.
- Radar queries: `DEVICE_DIRECTION` (UINT8) / `ANGLE_SENSOR_DATA` (UINT16, as the stock firmware), answered from `FP2Accel`, or upright/0 without `accel:`. The radar asks for the tilt only at boot.
- Presence/motion: the radar asks for its tilt once, ~1 s after it starts, and keeps the answer. A wrong answer (tilt 0 / orientation invalid because the accelerometer had no reading yet) leaves presence (0x0104) and motion (0x0103) silent and target coordinates squashed, while location reports keep coming. So with `accel:` + `reset_pin`, `setup()` defers the radar reset (`reset_pending_`) until `FP2Accel::has_reading()` (max `ACCEL_WAIT_MS`), and heartbeats before that reset do not start the configuration. The `restart_radar` button reruns the start-up; the reset pulse uses a named timeout (`radar_reset`), so a second press restarts the full pulse. 0x0103 is a movement event (0 enter, 1 leave, 6 approach, 7 away), exposed on the `event` platform as `movement`; the `motion` binary sensors are derived (`MotionTimer`: on per event, off on leave / presence clear / `motion_timeout`). Zone events (0x0115): 0x01 enter, 0x02 leave, 0x10 approach, 0x20 away (0x04/0x08 follow enter and leave); `zone_<n>.movement` events. Approach/away do not count as zone motion.
- `mode` (`RadarMode`, attribute 0x0116): zone detection 3, fall detection 8, sleep 9. The radar restarts itself after a mode change: `CONFIG_STATE_SWITCHING_MODE` waits `MODE_RESTART_MS`, at most `MAX_MODE_SWITCHES` times. `build_attribute_command_()` skips the attributes the mode does not use; `MODE_OPTIONS` and `require_mode()` check the YAML. Fall and sleep are from reverse engineering.
- ACK payload is `[attr][type 0][status]`: a non-zero status is a refusal (`write_acknowledged_(false)`), which reverts a runtime write and is only logged for a configuration write.
- `interference_area` / `exit_area` / `room_area` numbers (`DrawnArea`, `LabelGrid grids_[]`) work like the zone numbers; the edge grid is the inverse of `room_area`.
- Every report except location and heartbeat is logged at debug level with its raw value (formats are reverse-engineered; hansihe/AqaraPresenceSensorFP2ReverseEngineering has stock-firmware UART captures).
- Location reporting defaults on; with a `location_report` switch its restore mode (default `RESTORE_DEFAULT_ON`) decides the boot state.
- Enum values carry the enum name as prefix (`OP_CODE_ACK`, `ATTR_ID_ZONE_MAP`, …) per ESPHome's naming rule.

### ESPHome integration

- No `AUTO_LOAD`. Zone entities are on the `binary_sensor`, `number` and `select` platforms as `zone_<n>` (n = position in `zones:`), checked against the hub's zone count by `validate_zone_keys()`. The hub's `to_code` creates the zones before its first `await`, so the platform's index-based setters always find them.
- Numeric sensors are `sensor::SensorWithDedup<T>` (`SUB_SENSOR_WITH_DEDUP` for `target_count`, `radar_temperature` and `tilt_angle`, arrays for the per-target sensors; `LOG_SENSOR_WITH_DEDUP`). Other entities publish through `PUBLISH_STATE()`.
- `FP2Accel`: orientation debounce holds the last stable orientation for up to 30 invalid windows; a valid window resets the count. Axes decode with `encode_uint12()` / `high_nibble()` / `sign_extend<12>()`; setup failure through `setup_check()`.
- Accelerometer code is behind `USE_AQARA_FP2_ACCEL` (emitted only when `accel:` is configured), so radar-only configs need no `i2c`.
- Accelerometer entities (`vibration`, `tilt_angle`, `orientation`) live on the `aqara_fp2` platforms; `require_accel_for()` resolves `aqara_fp2_accel_id` only when one of them is configured.
- Grids: 14×14 ASCII → 40-byte map, rows 0–13, columns 2–15 of the radar's 20×16 map (`parse_ascii_grid()`).
- `FINAL_VALIDATE_SCHEMA` requires TX+RX, 8N1 and 890000 baud (baud not enforced on host).
- `test-accel.host.yaml` starts with `# linux-only` (host I2C only validates on Linux, so `script/clang-tidy.sh` skips it elsewhere).

---

## Component: `immich`

Slideshow of photos from an Immich album. Ported from the `immich` branch of the ESPHome fork. `Immich` (`PollingComponent` + `Parented<http_request::HttpRequestComponent>`) drives a linked `online_image` (`image:` platform).

### How it works

- `setup()` allocates the 4 KiB response buffer (12 KiB with a caption, whose EXIF data makes the response larger; `RAMAllocator`), adds `x-api-key` to the `online_image` request headers and stops the poller: the slideshow is idle until `immich.start`. It then runs on a self-rearming `set_timeout`, because the first tick of `start_poller()` comes at a random moment within 5 s. `stop()` also cancels a search the slideshow has in flight, not one started by `next_image`.
- `show_next_()`: skipped while a search runs (`container_`) or the `online_image` is still decoding. Starts `POST /api/search/random` with the non-blocking `http_request` API (`begin()`; body from `build_search_body_()`: `size: 1`, `type: IMAGE`, no people, EXIF only for the caption) and enables `loop()`, which `poll()`s until the headers arrive, then reads the body with `read_available()` (own `http_request` timeout between data) and disables itself in `finish_request_()`. `show_asset_()` parses only `[0].id` and the caption fields (ArduinoJson filter), checks it is a 36-char UUID, then sets the image URL to `<base>/api/assets/<id>/thumbnail?size=preview` (string reserved in `setup()`, prefix kept) and calls `update()` on the image.
- Selection: `album_id` and `person_id` (lists) and `favorites`, at least one. Immich ANDs the ids of a request (photos in all albums), so the component picks one album and one person per search, and tries again (`MAX_EMPTY_SEARCHES`) when that finds nothing. `immich.set_album` overrides the albums until reboot ("" = back to the configured ones) and restarts a search in flight.
- Dates: `taken_after` / `taken_before` become UTC strings in Python (Immich includes both ends). `on_this_day` (`USE_IMMICH_ON_THIS_DAY`): `pick_year_()` picks a random year not yet tried for this photo (`tried_years_`) or known empty today (`empty_years_`, only with one album and person), local midnights from `ESPTime`; `fallback` searches without dates. `can_search_again_()` decides on a retry. Test clock: `tests/fake_components/fake_time`.
- `next_image` while the `online_image` decodes sets `next_pending_`; the image's finished/error callback runs it with `defer()`. The same callback publishes `photo_date` / `photo_location`, so the caption belongs to the photo shown.
- Errors (request failed, no response: `status_code < 0` from http_request, HTTP status, truncated/oversized response, JSON error, no asset) log the details and set a warning with a short `LOG_STR` reason; a successful pick clears it.
- Actions `immich.start` / `immich.stop` / `immich.next_image` / `immich.set_album` are `register_apply_action` + `ApplyCall` (no C++ action classes), condition `immich.is_running`; `next_image` does not change the running state. `MULTI_CONF`.
- Test configs use `mipi_spi` (model `ILI9342`): `ili9xxx` is deprecated (removed in 2027.5.0).

---

## Component: `respeaker_lite`

XMOS XU316 audio processor of the Seeed ReSpeaker Lite (XIAO ESP32-S3), over I2C at 0x42. Ported from `formatBCE/Respeaker-Lite-ESPHome-integration` (`esphome/components/respeaker_lite`; same dual MIT/GPLv3 license as ESPHome, see its `LICENSE.md`; attribution in `docs/respeaker_lite.md` and the headers). Its `decimator` microphone is deliberately not ported: the example uses the stock `resampler` microphone (user's choice).

### How it works

- Control protocol: `resid, cmd (| 0x80 for reads), payload length, payload`; read answers start with a status byte (0 = done). DFU resid 240, configuration resid 241 (speaker mute cmd 0x10, mic mute cmd 0x01).
- `setup()` pulses `reset_pin`, then after `BOOT_DELAY_MS` reads the version (`check_version_after_boot_()`, `BOOT_VERSION_ATTEMPTS` (5) tries, 1 s apart, before it fails). With a bundled firmware and another version, and the found version ≥ `auto_update_min_version` (default 1.0.8, issue #94 upstream: older DFU erases the factory image), it runs DFU; below that it marks failed.
- `can_proceed()` holds later components until `ready_` (version read and, with firmware, matching). Setup priority `HARDWARE - 1.5` (below lights, so DFU automations can drive the LED).
- DFU is a `DfuPhase` state machine in `loop()`: DOWNLOAD (128-byte blocks, as many per loop as are ready within `DFU_LOOP_BUDGET_MS` (20 ms), paced by the GETSTATUS poll delay; ready = DFU_IDLE/DNLOAD_IDLE/MANIFEST_WAIT_RESET) → FINISH (empty block) → REBOOT → VERIFY (version every 500 ms). No ready state for `DFU_TIMEOUT_MS` (4 s) → timeout. Failures call `mark_failed` (XMOS has no usable firmware; justified exception to the setup-only rule) and then `on_error`, so a `flash` in `on_error` is refused. Exception: a manual update refused at SETALTERNATE wrote nothing and only calls `on_error`. Time differences go through `elapsed_ms()` because `start_dfu_update()` uses `millis()` and `loop()` the loop start time.
- A running DFU holds a `HighFrequencyLoopRequester` (`high_freq_`), released on completion or failure, so an update started after boot runs at the fast loop as during setup.
- Mic mute is polled every `MIC_MUTE_POLL_MS` (50 ms) only when the `mic_mute` binary sensor is configured; read errors set a warning. Without it, `set_ready_()` disables `loop()`; `start_dfu_update()` enables it again.
- `start_dfu_update()` refuses before the boot check (`boot_checked_`), while a DFU runs, and when failed (`mark_failed` disables `loop()`, so the DFU would never advance).
- Actions are `register_apply_action` + `ApplyCall` (no C++ action classes; 2026.11 can inline them); DFU automations use `build_callback_automations` with `DFU_AUTOMATIONS`. Uses `i2c.new_i2c_component()` and `status_comm_result()`.
- Firmware `url` (downloaded at validation into the external files dir) or `path`, checked against `md5`, embedded with `cg.progmem_array`. `on_begin/on_progress(x: float)/on_end/on_error(x: uint8)` (arg name `x` kept for upstream YAML compatibility).
- Entities via platforms (`binary_sensor: mic_mute`, `text_sensor: firmware_version`; `SUB_BINARY_SENSOR` / `SUB_TEXT_SENSOR`), guarded by `USE_BINARY_SENSOR` / `USE_TEXT_SENSOR`; no `AUTO_LOAD`.

### Example configs

`examples/respeaker_lite/respeaker-lite-base.yaml` is a remote package (loads the component from `github://remcom/esphome-component@${esphome_component_ref}`) and `respeaker-lite.yaml` the thin device config. The XMOS firmware URL points at this repo's copy, `firmware/respeaker_lite/respeaker_lite_i2s_dfu_firmware_48k_v1.1.0.bin`, at `${esphome_component_ref}` (byte-identical to Seeed's `..._48k_v1.1.0_ch0-asr_ch1-mww.bin`, md5 9297155d1bf3eb21a9d4db52a89ea0c6). A new firmware version gets a new file name; never replace the file in place, or pinned configs fail their md5 check. The example carries the owner's device changes from `../esphomedevices` (`common/respeaker-satellite-base.yaml`, `media-player-sendspin.yaml`): full-duplex I2S bus, `execute_from_psram: true` (replaces the raw `CONFIG_SPIRAM_RODATA` / `CONFIG_SPIRAM_FETCH_INSTRUCTIONS`; lets `i2s_audio` use smaller speaker DMA buffers), no `prefer_internal_ram` on `micro_wake_word` (starved the internal heap on 2026.11: speaker crackles, no wake word; not re-tested with `execute_from_psram`), Sendspin with pairing code and 24-bit streams (`media_bits_per_sample`, media resampler passes the bit depth through, codecs `[flac, pcm]`), `announcement_volume` + Announce volume number, unducking in `on_state` (not `on_idle`: music keeps playing), volume 0.4–0.85, resampler task stacks in internal RAM, Voice PE FLAC sounds plus the cloud-expired error sound, wake word audio (Voice PE 26.11: Home Assistant verifies the wake word; `apply_wake_word_sensitivity` lowers the cutoffs while `is_wake_word_audio_active()` and no timer rings, no wake sound, ducking on `on_wake_word_detected`; the example needs ESPHome 2026.12), timers with the stop word, separate waiting/listening LED phases (`on_listening` / `on_stt_vad_start`), user button pausing the Sendspin group when grouped. The optional second voice-assistant microphone (XMOS channel 1) is a commented override in `respeaker-lite.yaml`. Fleet-only settings (NVS encryption, network policy, logger levels, `flash_chip`, boot volume) stay in that repo. The examples are not in the CI compile matrix (the base package fetches the component from GitHub). `script/check-examples.sh` copies all of `examples/` into a temp dir, points `external_components` at the local `components/`, `packages` at the local base and the firmware at the local `.bin`, writes dummy secrets and runs `esphome config` (CI) or, with `compile`, `esphome compile`.


---

## Component: `thermia_itec_eco`

Thermia iTec Eco heat pump (Danfoss DHP-AQ controller) on its internal RS485 bus (RJ45 port 122/123: 1+2 A, 3+4 B, 5+6 GND, 7+8 +12 V). Register map from community reverse engineering: `ryckema/Thermia_itec` (XTR M + iTec Eco profile, MIT) and `piotr-romanowski/thermia-bus-sniffer` (Eco 8, MIT); see `docs/thermia_itec_eco.md` for sources and which values are unconfirmed.

### How it works

- Modbus RTU, 9600 8E1. The display panel is the only master; it polls slaves 0x02 (I/O board, FC23 read 15 @0xA7F8 / write 7 @0xA80C), 0x0A (room sensor slot, FC23 read 3 @0xB3B0 / write 3 @0xB3C4), 0x1E (outdoor unit, FC04 @0, FC16 @0) and writes settings pages to 0x0F (FC16 @1000…). 0x06 (online module slot) is ignored.
- Framing by CRC, not timing: `match_frame()` tries the request and reply lengths the function code allows (shortest first); unmatched bytes are skipped one at a time; a partial frame that stops growing for `RX_STALE_MS` loses its first byte. Replies carry no address, so a reply is decoded against the display's last request (`request_`, matched by slave, function and length).
- Register values go through `RegisterBlock::get()`; `handle_read_()` (slave replies) and `handle_write_()` (display requests) map them onto the `SensorType` / `BinarySensorType` tables. Sensors are deduplicated (`Deduplicator<float>`); 0x02 temperatures are whole °C with -1000 = absent probe (NaN), 0x1E unsigned values 0xFFFF = not available (NaN).
- `bus_timeout` (default 30 s, checked by a 1 s interval): warning, sensors NaN, binary sensors invalidated, `operating_mode` "Unknown"; cleared by the next valid frame. Counters and `room_sensor_active` keep their state.
- `update_warning_()` owns the component's one warning: bus lost, then another room sensor, then no room temperature. It clears before setting, because core ignores a new reason while a warning is set.
- Counters (`compressor_run_time`, `compressor_starts`, `defrost_count`; after `SENSOR_TYPE_FIRST_COUNTER`): from the outdoor unit's state bits; the first state after boot or a lost bus is a starting point, not an edge. Stored on compressor start/stop, defrost, every hour of running and at shutdown.
- `heat_energy`, `cop_day`, `cop_season`: energies stored under their own preference, hourly, at shutdown and at a period change. The period COPs need `power` and `time_id` (`USE_THERMIA_ITEC_ECO_TIME`), count all electricity and are unknown below `MIN_COP_WH`.
- `short_cycling` (`USE_THERMIA_ITEC_ECO_SHORT_CYCLING`): ring buffer of `max_starts` + 1 start times, not stored.
- `climate` platform (`HeatPumpClimate`, `USE_THERMIA_ITEC_ECO_CLIMATE`, needs `room_sensor`): heat only; the setpoint goes through the same request as the number, `climate_action_()` is idle during hot water.
- `heat_estimate:` (`USE_THERMIA_ITEC_ECO_HEAT_ESTIMATE`): flow = pump % × `flow_per_pump_percent`, heat = flow × 1160 × (condenser out − in), COP from the summed heat and `power` of samples with the compressor on, no defrost and ≥ 100 W; six samples per `update_interval`.
- The settings page (0x0F @1000) is only sent when a setting changes on the display (or during an online-module session), so those sensors are often unknown.

### Room sensor emulation (`room_sensor:`)

- Compiled only when configured (`USE_THERMIA_ITEC_ECO_ROOM_SENSOR`); only then is TX required. Reply `0A 17 06 <temp ×10> <setpoint request> <top-up request> CRC` to the 0x0A poll, sent from `loop()` after the poll was parsed and only if nothing else arrived since (display waits ~145 ms), with the 3.5-character frame gap (`FRAME_GAP_US`) since the last received byte.
- No reply when the poll may be older than `REPLY_WINDOW_MS` (100 ms; its age is counted from the last UART check before it was read), when the `room_sensor` switch is off (default `RESTORE_DEFAULT_OFF`, applied in `setup()` with `Switch::restore(false)` through `write_state()`; without the switch the emulation is always on), when the input sensor is NaN, outside 0–40 °C or older than `room_sensor.timeout` (default 1 h), or after another room sensor answered (`peer_detected_`, warning, until reboot). Our own reply echoed by the transceiver is recognised (`last_reply_`) and not taken for another sensor.
- `check_room_sensor_()` (every second): room input freshness, warning (60 s grace after boot), `room_sensor_active` (a reply within 15 s) and pending requests. Requests are refused without a fresh room temperature and dropped when it goes stale or after `REQUEST_TIMEOUT_MS` (60 s).
- When `temperature` is a `homeassistant` sensor (`USE_THERMIA_ITEC_ECO_API_INPUT`), the timeout only runs while no API client subscribes to states: Home Assistant sends changes only (`test-homeassistant.host.yaml`).
- Setpoint request (@46001, whole °C, 10–30): repeated until the display pushes the same value in 0xB3C5, at most `MAX_SETPOINT_REPLIES` (5) replies. The number entity shows 0xB3C5 except while a request is pending. Top-up (@46002 = 1) is one-shot; 0xB3C6 = 2 while it runs.

---

## Component: `shelly_ht_gen3`

Shelly H&T Gen3 (ESP32-C3, SHT31, UC8119 segment e-paper over I2C at 0x50, 4× AA / USB-C). Reworked (not a copy) from oxynatOr's `shelly_ht_display` and `uc8119` (MIT): merged into one component because components here must not depend on each other, non-blocking refresh, new config layout. Keep the "Changes from the original" list in `docs/shelly_ht_gen3.md` current. Siekoo font dropped (CC-BY-NC-ND-4.0, no modified copies; user's decision): fonts are `seg7alpha` (default) and `classic` in `seg7_font.h`.

### How it works

- `ShellyHTGen3` (`PollingComponent` + `I2CDevice`, constructor: reset pin, busy pin, temperature and humidity sensors) owns `UC8119` (plain class, writes through the hub's `I2CDevice`). The hub builds the framebuffer (`check_and_update_()`, only when something shown changed) and commits it.
- `UC8119::setup()` puts the enable pin low and the reset pin high (`setup_output_pin()`) before the power-on steps. Display errors go through `status_comm_result()` ("Display refresh failed").
- `UC8119` runs refreshes as a list of `PanelOp` steps (COMMAND / WAIT_BUSY / DELAY / ENABLE / RESET, max `MAX_PANEL_OPS`) advanced by `step()` from the hub's `loop()`; `loop()` is disabled when idle. A commit while busy sets `commit_pending_`. `finish()` runs the steps blocking: only for OTA screens (an `ota::OTAGlobalStateListener`, registered via `ota.request_ota_state_listeners()`), since the OTA holds the loop.
- Cold boot: power-on, and the first commit is a full refresh (clear, white, content). Deep sleep: `teardown()` finishes the refresh, saves `committed_fb_` to RTC memory (`PanelRtcState`) and powers the panel off (POF, enable low); the next wake sends it as the old framebuffer (reg 0x1C) for a differential refresh. `on_powerdown()` cuts power if teardown did not finish; an interrupted refresh (or any I2C error / busy timeout, which also sets a warning) invalidates the RTC copy so the next wake does a full refresh.
- Full refresh: requested, every `full_update_every` commits (count kept in RTC), or `ghost_clear_interval` awake.
- Deep sleep mode is `USE_DEEP_SLEEP` minus USB (battery presence off). `wifi_update_every` > 0: wakes that are not every Nth (nor a button wake: GPIO/EXT0/EXT1 in `esp_sleep_get_wakeup_causes()` on IDF 6, else `deep_sleep::get_wakeup_cause()`, whose single cause puts the timer first) clear Wi-Fi's `enable_on_boot` in `setup()` (the hub sets up before Wi-Fi, whose `setup()` would undo a `disable()`) and redraw with a fresh reading, or after `reading_timeout` with the one cached in RTC (`DisplayRtcState`); `on_ready` fires once the panel is idle.
- Battery (`battery:` block, `USE_SHELLY_HT_GEN3_BATTERY`): references an ADC `VoltageSampler`, a presence binary sensor and a `BinaryOutput`; divider powered, sampled after `BATTERY_SETTLE_MS` via `set_timeout`, powered off. Drawing waits for a read in progress (`battery_pending_`). Entities `battery_voltage`, `battery_level` (sensor) and `external_power` (binary_sensor) need it (`require_battery()` final validator).
- Readings: the first drawing waits for both sensors (max `FIRST_READING_TIMEOUT_MS`, 10 s, or `reading_timeout` on a wake without Wi-Fi); NaN is `READING_UNKNOWN`, drawn as dashes. `temperature_min_change` / `humidity_min_change` hold back small changes until another redraw.
- Low battery (`battery: low_level`, default 10 %, 5 % hysteresis kept in RTC): "Lo" instead of the clock, empty battery icon, `low_battery` binary sensor, `is_battery_low()` for `on_update` lambdas that blank the clock.
- Icons (`icons:` block, `Icon` enum) default: frost below 3 °C, globe while Wi-Fi is connected.
- Device configs (`../esphomedevices/common/shelly-ht-gen3.yaml`) end each Wi-Fi wake from YAML (`api.connected`, reading, 2 s, `deep_sleep.enter`) and keep `deep_sleep.prevent` on OTA begin and on USB.

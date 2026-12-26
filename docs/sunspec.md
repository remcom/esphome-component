# sunspec — SunSpec Modbus TCP server

> Previously published as [remcom/sunspec-esphome](https://github.com/remcom/sunspec-esphome).

Custom ESPHome external component that runs a **SunSpec Modbus TCP server** (default port 502) directly on an ESP. It reads live inverter data from existing ESPHome sensors and serves it to any SunSpec-compatible energy manager (Victron, SolarEdge, Fronius, etc.). It also accepts power limit commands from SunSpec clients and relays them back to the inverter over RS485 Modbus.

Built for a **Solis single-phase inverter** bridged via an ESP32 (m5stack-atom, ESP-IDF), but the sensor IDs and power limit register are configurable via YAML.

## Features

- SunSpec Models 1 (Common), 101/103 (Single/Three-phase inverter), 120 (Nameplate), 123 (Controls), 160 (power per string, optional)
- FC03/FC04 read registers, FC06/FC16 write — power limit (WMaxLimPct), enable (WMaxLim_Ena) and revert timeout (WMaxLimPct_RvrtTms)
- Power limit write-back to inverter over RS485 via `modbus_controller` or a `number` entity, forwarded only when the limit changes
- `on_power_limit` automation trigger for custom write-back logic
- Power scale factor chosen from `rated_power`, so inverters above ~21 kW fit the 16-bit power registers
- Optional DC-side sensors (power, voltage, current), apparent and reactive power, power factor and a fault state
- Entities for the active power limit and the connected clients
- Event-driven register updates — registers are patched when a sensor publishes, not polled
- Stale-data detection: sensors that stop updating are reported as "not implemented" and the inverter state falls back to *Off*
- Configurable port, unit address, and connection limit (up to 8 simultaneous clients)
- Multiple server instances per device (one per port)
- Requires ESPHome 2026.12.0 or newer. Compile-tested on ESP32 (ESP-IDF and Arduino), ESP8266 and RP2040 (Pico W); the server uses ESPHome's `socket` component, so other platforms it supports should work too

## Installation

```yaml
external_components:
  - source:
      type: git
      url: https://github.com/remcom/esphome-component
      ref: 2026.12.1
    refresh: 1d
    components:
      - sunspec
```

## Configuration

A complete device configuration: [`examples/sunspec/solis-sunspec.yaml`](../examples/sunspec/solis-sunspec.yaml).

```yaml
sunspec:
  # Server settings (all optional)
  port: 502
  address: 1               # reported in the Model 1 DA register (any unit ID is served)
  max_connections: 4       # 1-8 simultaneous TCP clients
  stale_timeout: 5min      # report sensors as unavailable after this; 0s disables
  allowed_ips:             # optional: only these clients may connect
    - 192.168.1.20         # e.g. the energy manager

  # Device identification (shown to SunSpec clients)
  manufacturer: "Solis"
  model: "S6-GR1P3K-M"
  serial_number: "12345678"    # optional
  version: "1.0.0"             # optional, default "1.0"
  rated_power: 3000            # watts, 1 to 2000000

  # Sensor references (ESPHome sensor IDs)
  phases: 1                          # 1 (Model 101, default) or 3 (Model 103)
  ac_power: ac_power                 # required
  ac_voltage: ac_voltage             # required (phase A voltage for phases: 3)
  ac_frequency: ac_frequency         # required
  temperature: inverter_temp         # required
  ac_current: ac_current             # optional total current (derived from power/voltage for phases: 1 if omitted)
  energy_total: energy_total         # optional (kWh)
  dc_power: dc_power                 # optional
  dc_voltage: dc_voltage             # optional
  dc_current: dc_current             # optional
  # apparent_power: apparent_power   # optional (VA)
  # reactive_power: reactive_power   # optional (var)
  # power_factor: power_factor       # optional (-1 to 1)
  # fault: inverter_fault            # optional binary sensor, on = inverter fault

  # Optional: power per string (MPPT input), Model 160
  # strings:
  #   - name: East
  #     voltage: east_voltage
  #     current: east_current
  #   - name: West
  #     power: west_power

  # Three-phase only (phases: 3)
  # ac_current_phase_a: current_l1
  # ac_current_phase_b: current_l2
  # ac_current_phase_c: current_l3
  # ac_voltage_phase_b: voltage_l2
  # ac_voltage_phase_c: voltage_l3

  # Power limit write-back: choose option A or B (not both); option C combines with either
  # Option A: via a number entity (recommended)
  power_limit_number_id: power_limit # ESPHome number entity ID (0–100 = limit %, 110 = unlimited)

  # Option B: direct Modbus register write (legacy)
  # modbus_controller_id: modbus_master
  # power_limit_register: 3051       # Solis RS485 register for power limit
  # power_limit_multiply: 100        # register units per percent; the Solis register is in 0.01 %

  # Option C: custom automation (works on its own, without modbus_controller or number)
  # on_power_limit:
  #   - logger.log:
  #       format: "Power limit %.1f%% (enabled: %d)"
  #       args: [level, enabled]

  # Check that the inverter uses the limit, see Power Limiting
  # power_limit_feedback: reported_limit

  # Fail-safes, see Power Limiting
  # default_revert_timeout: 10min
  # restore_full_power_after: 5min

sensor:
  - platform: sunspec
    power_limit:
      name: Power limit
    connected_clients:
      name: SunSpec clients

binary_sensor:
  - platform: sunspec
    limiting:
      name: Power limited
```

The `power_limit_number_id` approach routes the limit through an existing `modbus_controller` number entity. Define it alongside your other number entities:

```yaml
number:
  - platform: modbus_controller
    modbus_controller_id: modbus_master
    id: power_limit
    name: Limit output power
    register_type: holding
    address: 3051           # = 3052 - 1 (Solis)
    value_type: S_WORD
    unit_of_measurement: '%'
    entity_category: config
    icon: mdi:percent
    mode: box
    min_value: 0
    max_value: 110
    multiply: 100
```

### Options

| Key | Required | Description |
|-----|----------|-------------|
| `port` | no | TCP port to listen on (default `502`) |
| `address` | no | Modbus unit address reported in the Model 1 DA register, 1–247 (default `1`); requests for any unit ID are served |
| `max_connections` | no | Simultaneous TCP clients, 1–8 (default `4`). Registered with ESPHome together with the listening socket, so the platform sizes its lwIP socket pools for them |
| `allowed_ips` | no | IPv4 addresses or networks (`192.168.1.20`, `192.168.1.0/24`) that may connect; others are closed at once (logged at most every 5 s). Default: any client. Recommended, since power limit writes are unauthenticated |
| `stale_timeout` | no | Mark sensor values "not implemented" after no update for this long (default `5min`, `0s` disables) |
| `manufacturer` | yes | Manufacturer string (ASCII, max 32 chars) |
| `model` | yes | Model string (ASCII, max 32 chars) |
| `serial_number` | no | Serial number string (ASCII, max 32 chars) |
| `version` | no | Firmware version string (ASCII, max 16 chars, default `1.0`) |
| `rated_power` | yes | Inverter rated power in watts (1–2000000). Also sets the scale factor of the power registers (W_SF, DCW_SF, WRtg_SF): 0 up to 21844 W, 1 up to 218446 W, 2 above |
| `phases` | no | `1` (Model 101, default) or `3` (Model 103) |
| `ac_power` | yes | ESPHome sensor ID for AC power (W) |
| `ac_voltage` | yes | ESPHome sensor ID for AC voltage (V); phase A voltage when `phases: 3` |
| `ac_frequency` | yes | ESPHome sensor ID for AC frequency (Hz) |
| `temperature` | yes | ESPHome sensor ID for inverter temperature (°C) |
| `ac_current` | no | ESPHome sensor ID for total AC current (A); derived from power/voltage for single-phase if omitted |
| `ac_current_phase_a/b/c` | no | Per-phase current sensors (`phases: 3` only) |
| `ac_voltage_phase_b/c` | no | Phase B/C voltage sensors (`phases: 3` only) |
| `energy_total` | no | ESPHome sensor ID for lifetime energy (kWh) |
| `dc_power` | no | ESPHome sensor ID for DC power (W) |
| `dc_voltage` | no | ESPHome sensor ID for DC voltage (V) |
| `dc_current` | no | ESPHome sensor ID for DC current (A) |
| `apparent_power` | no | ESPHome sensor ID for apparent power (VA) |
| `reactive_power` | no | ESPHome sensor ID for reactive power (var) |
| `power_factor` | no | ESPHome sensor ID for the power factor (-1 to 1; served as a percentage) |
| `fault` | no | ESPHome binary sensor ID that is on while the inverter reports a fault: the inverter state (`St`) is then *Fault* (7). Without fresh `ac_power` it stays *Off* |
| `strings` | no | List of 1–8 strings (MPPT inputs), each with an optional `name` (ASCII, max 16 chars, default `String 1`, …) and sensor IDs `power` (W), `voltage` (V), `current` (A), `energy` (kWh) and `temperature` (°C). At least one of the first three; without `power` it is voltage × current. Adds Model 160 |
| `power_limit_number_id` | no | ESPHome `number` entity ID to route power limit through (recommended). Cannot be combined with `modbus_controller_id`. The number must accept `0` and `110` (`min_value` ≤ 0, `max_value` ≥ 110): a value outside its range is dropped, so a number with `max_value: 100` would never leave curtailment. Config validation checks the `min_value`/`max_value` keys in YAML; a number platform that sets its bounds in code is checked at boot instead, and sunspec then fails to set up with an error in the log |
| `modbus_controller_id` | no | ID of your `modbus_controller` component (required together with `power_limit_register`) |
| `power_limit_register` | no | RS485 register address (0–65535) for direct power limit write (legacy; required together with `modbus_controller_id`) |
| `power_limit_multiply` | no | Register units per percent for `power_limit_register`, 1–655 (default `1`). **Solis register 3051 counts in 0.01 %: set `100`**, or a limit of 50 % is written as 0.5 % and "full power" as 1 % |
| `default_revert_timeout` | no | Revert timeout for energy managers that never write `WMaxLimPct_RvrtTms` (default `0s`: no revert; at most 1 day) |
| `restore_full_power_after` | no | Write full power this long after boot when no limit command arrived (default: off). Needs a write-back option or `on_power_limit` |
| `power_limit_feedback` | no | ESPHome sensor ID with the limit the inverter reports, in % (100 or more = full power). Compared with the requested limit, see [Power Limiting](#power-limiting) |
| `power_limit_feedback_delay` | no | Time the inverter gets to take over a new limit, and the sensor to read it (default `60s`) |
| `on_power_limit` | no | Automation triggered on limit commands; provides `level` (float, %) and `enabled` (bool) |

### Entities

| Platform | Key | Description |
|----------|-----|-------------|
| `sensor` | `power_limit` | Limit in force in %; 100 while the inverter is not limited |
| `sensor` | `connected_clients` | Number of connected Modbus TCP clients (diagnostic) |
| `binary_sensor` | `limiting` | On while a limit is enabled |
| `binary_sensor` | `limit_mismatch` | On while the inverter reports another limit than requested (diagnostic; needs `power_limit_feedback`) |

With several `sunspec:` instances, set `sunspec_id` on the platform entry. `power_limit` and `limiting` show what the energy manager asked for; `limit_mismatch` tells whether the inverter follows.

## SunSpec Register Map

| Range | Model | Content |
|-------|-------|---------|
| 40000–40069 | 1 | Common block (manufacturer, model, serial, version, unit address) |
| 40070–40121 | 101/103 | Inverter (power, voltage, current, frequency, VA, var, power factor, temperature, energy, DC values, state) |
| 40122–40149 | 120 | Nameplate (DER type, rated power) |
| 40150–40175 | 123 | Controls (WMaxLimPct @ 40155, WMaxLim_Ena @ 40159) |
| 40176–40177 | — | End model (ID 0xFFFF, length 0) |

With `strings`, Model 160 (Multiple MPPT) starts at 40176: 10 registers, then 20 per string (ID, name, current,
voltage, power, energy, temperature, state). The end model follows it.

## Power Limiting

Write `WMaxLimPct` (register 40155, scale factor -2, so `10000` = 100.00 %) and `WMaxLim_Ena` (register 40159, `1` = enabled). Writes are accepted in the Model 123 control window (40152–40172); scale factors are read-only. Out-of-range values are rejected with Modbus exception 0x03 and not stored: `WMaxLimPct` above `10000`, or a `WMaxLim_Ena` other than 0/1. So are commands the component cannot carry out: `Conn = 0` (disconnect), `OutPFSet_Ena = 1` (power factor) and `VArPct_Ena = 1` (reactive power). To stop the inverter, limit it to 0 %. An FC16 write with any invalid value changes nothing.

**Revert timeout:** when `WMaxLimPct_RvrtTms` (register 40157, seconds) is set to a value other than `0` or `0xFFFF` while the limit is enabled, the limit is disabled again (`WMaxLim_Ena = 0`, full power) if no new limit command arrives within that time. Every write to `WMaxLimPct`, `WMaxLim_Ena` or `WMaxLimPct_RvrtTms` restarts the timer. This keeps the inverter from staying limited when the energy manager disappears. Many managers never write this register; `default_revert_timeout` then applies. A manager that writes `0` explicitly gets no revert. Choose a timeout longer than the interval at which the manager repeats its commands, or the limit drops out in between.

**Change detection:** energy managers re-send the same limit every few seconds. The write-back (number entity or register write) only runs when the limit actually changes; an unchanged limit is forwarded again at most once every 5 minutes, in case the inverter missed a write. With `modbus_controller` write-back, a write that fails or gets no response is retried after 5 s, then at doubling intervals up to 5 minutes, until the inverter acknowledges it; this also covers the write that ends a limit after the revert timeout. A retry does not fire `on_power_limit` again. This keeps traffic down on the RS485 bus and avoids wearing out inverters that store the limit in EEPROM.

**Via number entity (`power_limit_number_id`, recommended):**
- When `WMaxLim_Ena = 1`: sets the number entity to the limit percentage (0–100)
- When `WMaxLim_Ena = 0`: sets the number entity to `110` (maps to "unlimited" / full power)
- The number entity's own `multiply` and write logic handles the actual Modbus write

**Via direct register write (`power_limit_register`, legacy):**
- When `WMaxLim_Ena = 1`: queues a write of the limit percentage × `power_limit_multiply` (rounded) to `power_limit_register`
- When `WMaxLim_Ena = 0`: queues a write of 100 % × `power_limit_multiply` (full power restore)
- Writes are asynchronous — executed on the Modbus controller's next poll cycle

**Via `on_power_limit` automation:** fires on every limit command (including unchanged repeats and revert-timeout expiry) with `level` (0–100, float) and `enabled` (bool), in addition to any write-back configured above.

**Checking the limit (`power_limit_feedback`):** an inverter can acknowledge a limit and still not use it, or
lose it at a restart. Give the component a sensor that reads the limit back from the inverter, and it
compares the two every second. When they differ by more than 1 % for a limit that is older than
`power_limit_feedback_delay`, `limit_mismatch` turns on and the component has a warning. It only warns; the
write-back above is not repeated faster. Nothing is compared before the first command after boot.

```yaml
sensor:
  - platform: modbus_controller
    modbus_controller_id: modbus_master
    id: reported_limit
    register_type: holding
    address: 3051           # Solis; read back from the register the limit is written to
    value_type: S_WORD
    filters:
      - multiply: 0.01

sunspec:
  # ...
  power_limit_feedback: reported_limit
```

Choose a delay longer than the sensor's update interval. Reading the register back shows that the inverter
stored the limit; a register with the limit in force, if your inverter has one, is the better source.

On ESP32 reboot, `WMaxLim_Ena` defaults to `0` and `WMaxLimPct` defaults to `10000` (100.00 %). The inverter's own power limit state is not read back on startup — re-apply any desired limit after reboot. An inverter that was limited when the ESP restarted therefore stays limited until the next command. With `restore_full_power_after` the component writes full power when no limit command came within that time after boot; any command cancels it. It is off by default because it writes to the inverter without being asked.

## Scope / Limitations

- No persistent energy counter across reboots
- Only `WMaxLimPct_RvrtTms` is acted upon; the other Model 123 window/ramp timers (`*_WinTms`, `*_RmpTms`) are stored but ignored
- No phase-to-phase voltages (PPVphAB/BC/CA report "not implemented")
- No authentication — Modbus TCP is unauthenticated by design; run it on a trusted network segment and restrict clients with `allowed_ips`
- Multiple `sunspec:` instances are supported, but each needs a unique `port`, which must also differ from a `grid_meter` on the same device

## Running tests

From the repository root, after `pip install -r requirements.txt`.

Schema tests (no hardware required):

```bash
pytest tests/sunspec/test_schema.py -v
```

Integration tests run against a flashed device. Tests that write power-limit registers are skipped unless you pass `--allow-writes`; on a device with write-back configured they briefly limit the real inverter (to 50–80 %):

```bash
pytest tests/sunspec/test_sunspec.py --device-ip=<DEVICE_IP> -v [--allow-writes]
```

…or against a host build of the test configuration (fixed sensor values, template number for write-back, port 5021):

```bash
esphome compile tests/components/sunspec/test-number.host.yaml
tests/components/sunspec/.esphome/build/sunspec-number-host/.pioenvs/sunspec-number-host/program &
pytest tests/sunspec/test_sunspec.py --device-ip=127.0.0.1 --device-port=5021 --allow-writes -v

# Modbus write-back with a fake inverter; starts the program itself
esphome compile tests/components/sunspec/test-modbus.host.yaml
pytest tests/sunspec/test_host_build.py --host-builds -v
```

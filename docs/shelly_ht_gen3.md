# shelly_ht_gen3 — Shelly H&T Gen3 display and battery

Runs ESPHome on the Shelly H&T Gen3 (S3SN-0U12A: ESP32-C3, SHT31 temperature and humidity sensor,
UC8119 segment e-paper, 4× AA or USB-C). The component:

- drives the segment e-paper (UltraChip UC8119 over I2C): temperature, humidity, clock, Wi-Fi signal,
  battery and seven icons
- refreshes the panel without blocking the main loop, and finishes the refresh and powers the panel
  off before deep sleep, keeping its content in RTC memory so the next wake draws a partial refresh
  (no white flash)
- measures the batteries (switched voltage divider) and reports external power
- shows OTA progress on the display
- can skip Wi-Fi on most wakes (`wifi_update_every`) and redraw only the clock

Temperature and humidity come from ESPHome's stock `sht3xd` sensor; the component only displays them.

![The display with normal readings, a low battery, no sensor reading, and at the start of an update](images/shelly_ht_gen3.svg)

*Drawing, not a photo: the characters are the ones the component shows, their place on the panel is
approximate.*

Based on [oxynatOr/esphome-shelly_ht_gen3](https://github.com/oxynatOr/esphome-shelly_ht_gen3)
(`shelly_ht_display`) and [oxynatOr/esphome-uc8119](https://github.com/oxynatOr/esphome-uc8119)
(`uc8119`), both MIT. This is not a copy of those components but a reworked version: the panel
protocol, LUTs, segment map and display layout come from them, while the structure, refresh handling
and configuration were rewritten. See [Changes from the original](#changes-from-the-original); the
configuration is not compatible with the original components.

## Changes from the original

- **One component.** `uc8119` and `shelly_ht_display` are merged into `shelly_ht_gen3`, with the panel
  driver as an internal class (components in this repository do not depend on each other).
- **Non-blocking refresh.** The original blocked the main loop for the whole refresh (seconds for a
  full one). Refreshes now run as steps from `loop()`, which sleeps while the panel is idle.
- **Clean shutdown.** The component finishes a running refresh and powers the panel off itself before
  deep sleep or a reboot (`teardown()`); no `power_off()` lambda in `on_shutdown` anymore. An
  interrupted refresh, a failed I2C write or a busy timeout makes the next wake draw a full refresh and
  sets a warning (the original ignored I2C errors).
- **First boot draws once.** The original drew a blank full refresh at boot and then the content; now
  the first refresh is a full refresh with the content.
- **OTA screens built in.** They follow ESPHome's OTA state, so the `ota:` lambdas are no longer needed.
- **Configuration reorganised.** Battery hardware under `battery:`, icon sensors under `icons:`, output
  entities on the `sensor` / `binary_sensor` platforms (`battery_level` instead of `battery_percent`),
  `on_update` / `on_ready` as callback automations. The lambda icon functions became
  `show_icon(ICON_..., on)`.
- **Fixes.** `temperature_unit: F` was ignored; the battery bars were only drawn with a battery level
  entity configured and a battery change did not redraw the display; `dump_config` reported the wrong
  font.
- **Battery read without blocking.** The divider settle time is a timeout instead of a `delay()`; drawing
  waits for it (10 ms), so the first drawing of a wake has the battery level.
- **Below -9.9 degrees** the temperature is shown in whole degrees (`-12`): the sign takes a digit.
- **From 100 degrees** (Fahrenheit) the temperature is shown in whole degrees; the original stopped at 99.9.
- **Unknown readings are shown as dashes** instead of leaving the last reading on the display.
- **Low battery warning**, and optional minimum changes before a redraw.
- **Wakes without Wi-Fi wait for the sensor** (`reading_timeout`) and show a fresh reading instead of
  the previous one.
- **Siekoo font removed.** Its license (CC-BY-NC-ND-4.0) does not allow modified copies; `seg7alpha` is
  the default.
- **ESPHome 2026.12 conventions** (naming, `constexpr`, `sensor_schema` presets, deep sleep wake cause
  from the `deep_sleep` component, `setup_output_pin()`); requires ESPHome 2026.12.0 or newer.
- **Wi-Fi really stays off on skipped wakes.** Wi-Fi is kept from starting (`enable_on_boot` off)
  instead of disabled before it was set up, which it then undid. A button press that coincides with
  the sleep timer still counts as a button wake on ESP-IDF 6.

## Installation

```yaml
external_components:
  - source: github://remcom/esphome-component@2026.12.1
    components: [shelly_ht_gen3]
```

Flashing: convert over the air from stock firmware 2.0.1 with
[free-shelly-ota](https://github.com/oxynatOr/free-shelly-ota) (stock refuses the update below 35 %
battery). The device then keeps Shelly's bootloader and partition table at 0xf000, so the ESPHome
config needs the stock partition layout (`HTG3-stock.csv` in the upstream repository) and
`CONFIG_PARTITION_TABLE_OFFSET: "0xf000"`. The UART fallback is the 7-pad test header, with BOOT/GPIO9
(pad 7) held to GND (pad 4) at power-on. GPIO18 (battery divider enable) is also USB D-, so log to
UART0 (`logger: hardware_uart: UART0`).

## Configuration

A complete device configuration: [`examples/shelly_ht_gen3/shelly-ht-gen3.yaml`](../examples/shelly_ht_gen3/shelly-ht-gen3.yaml).

```yaml
i2c:
  sda: GPIO1
  scl: GPIO3
  frequency: 100kHz

sensor:
  - platform: sht3xd
    address: 0x44
    update_interval: 2s
    temperature:
      id: ht_temperature
      name: Temperature
    humidity:
      id: ht_humidity
      name: Humidity
  - platform: wifi_signal
    id: wifi_signal_db
  # Sampled by the component while it holds GPIO18 high
  - platform: adc
    id: ht_battery_adc
    pin: GPIO4
    attenuation: 12db
    samples: 15
    update_interval: never
    internal: true
  - platform: shelly_ht_gen3
    battery_voltage:
      name: Battery voltage
    battery_level:
      name: Battery

output:
  - platform: gpio
    id: ht_battery_power_enable
    pin: GPIO18

binary_sensor:
  - platform: gpio
    id: ht_battery_presence
    internal: true
    pin:
      number: GPIO5
      inverted: true
  - platform: shelly_ht_gen3
    external_power:
      name: External power

time:
  - platform: homeassistant
    id: time_now

shelly_ht_gen3:
  id: ht
  reset_pin: GPIO7
  busy_pin: GPIO6
  enable_pin: GPIO10
  temperature_sensor: ht_temperature
  humidity_sensor: ht_humidity
  wifi_signal_sensor: wifi_signal_db
  time_id: time_now
  battery:
    adc_sensor: ht_battery_adc
    presence_sensor: ht_battery_presence
    power_enable: ht_battery_power_enable
    divider: 3
```

### Options

| Key | Default | Description |
|-----|---------|-------------|
| `reset_pin` | required | Panel reset (GPIO7) |
| `busy_pin` | required | Panel busy, low while busy (GPIO6) |
| `enable_pin` | — | Panel power gate (GPIO10); switched off before deep sleep |
| `address` | `0x50` | I2C address of the UC8119 |
| `temperature_sensor` | required | Sensor shown on the big digits |
| `humidity_sensor` | required | Sensor shown as humidity |
| `wifi_signal_sensor` | — | Wi-Fi signal (dBm) shown as 0–4 bars |
| `time_id` | — | Time source; the clock is drawn from the system clock, which keeps running in deep sleep, and redrawn when the time syncs |
| `font` | `seg7alpha` | `seg7alpha` (every letter differs from every digit) or `classic`. Only affects text (`show_text_*`, OTA screens); digits are the same |
| `temperature_unit` | `C` | `C` or `F` |
| `time_format` | `24h` | `24h` or `12h` |
| `am_pm_indicator` | `arrow` | With `12h`: `arrow` (arrow icon on for PM), `leading_zero` (08:30 AM, 8:30 PM) or `none` |
| `update_interval` | `1s` | How often the readings are checked; the panel only refreshes when something shown changes |
| `full_update_every` | `10` | Full (ghost-clearing) refresh every N refreshes, counted across deep sleep; 0 = never |
| `ghost_clear_interval` | `30min` | Full refresh after this time awake (always-on only: the uptime restarts every wake); 0 = never |
| `wifi_update_every` | `5` | Deep sleep: connect Wi-Fi only every Nth wake (and on every button wake); on other wakes the component keeps Wi-Fi from starting. 0 = every wake |
| `reading_timeout` | `2s` | On a wake without Wi-Fi: how long to wait for the first temperature and humidity before the last reading is drawn instead. Drawing starts as soon as both are there; give the sensor a short `update_interval` (2 s or less) |
| `temperature_min_change` | `0.1°C` | Smallest temperature change that redraws the display. A smaller change shows with the next redraw (for example of the clock) |
| `humidity_min_change` | `1%` | The same for humidity, 1–50 % |
| `icons` | — | Binary sensors that drive the icons: `frost`, `heating`, `ventilator`, `bluetooth`, `globe`, `calendar`, `arrow`. Without one, frost is on below 3 °C, globe while Wi-Fi is connected, the others off |
| `battery` | — | Battery measurement, see below |
| `on_update` | — | Runs after the display content is built and before it is drawn; lambdas can change it |
| `on_ready` | — | Runs on a wake without Wi-Fi once the display is drawn: put the device to sleep here |

`battery`:

| Key | Default | Description |
|-----|---------|-------------|
| `adc_sensor` | required | ADC sensor on the divider (GPIO4), `update_interval: never` |
| `presence_sensor` | required | Binary sensor that is on with batteries inserted (GPIO5) |
| `power_enable` | required | Output that powers the divider (GPIO18); on only for the read |
| `divider` | `2.263` | Divider ratio (the devices.esphome.io page uses 3); compare *Battery voltage* with a multimeter |
| `empty_voltage` / `full_voltage` | `4.0V` / `6.0V` | Voltages for 0 % and 100 % |
| `low_level` | `10%` | At or below this level the clock shows `Lo` and the battery icon is empty, until the level is 5 % higher; 0 = never |
| `update_interval` | `15s` | Time between battery reads (the first read is at boot) |

### Entities

| Platform | Key | Description |
|----------|-----|-------------|
| `sensor` | `battery_voltage` | Battery voltage (diagnostic). Needs `battery` |
| `sensor` | `battery_level` | Battery level in % (also shown as 0–4 bars). Needs `battery` |
| `binary_sensor` | `external_power` | On without batteries (USB). Needs `battery` |
| `binary_sensor` | `low_battery` | On at or below `low_level`. Needs `battery` |

### Lambdas

`id(ht)` offers, for use in `on_update` (the display is redrawn right after) or elsewhere:

- `show_text_big("abc")` (3 characters on the temperature digits), `show_text_clock("abcd")`
  (4 characters on the clock digits)
- `show_temperature(celsius, fahrenheit)`, `show_humidity(h)`, `show_time(h, m)`, `show_battery(bars)`,
  `show_signal(bars)`, `show_icon(shelly_ht_gen3::ICON_HEATING, on)`, `show_colon(on)`,
  `show_decimal_point(on)`, `show_degree(on)`, `show_percent(on)`, `show_unit('C')`
- `request_full_refresh()`, `is_battery_present()`, `is_battery_low()`, `is_wifi_skipped()`, `is_deep_sleep_mode()`

Example: blank the clock (with a 15 minute sleep it would be up to 15 minutes behind), but keep the
low battery warning, which is shown in its place:

```yaml
shelly_ht_gen3:
  # ...
  on_update:
    - lambda: |-
        if (!id(ht).is_battery_low()) {
          id(ht).show_text_clock("    ");
          id(ht).show_colon(false);
        }
```

## Battery operation

With `deep_sleep:` in the config the component runs in deep sleep mode, unless no batteries are
inserted (USB): then it stays awake. Each wake:

1. reads the sensors and draws the display (partial refresh against the content kept in RTC memory)
2. on a Wi-Fi wake, publishes to Home Assistant; your config ends the wake (for example a script that
   waits for `api.connected` plus the first reading and then calls `deep_sleep.enter`)
3. on a wake without Wi-Fi (`wifi_update_every`), `on_ready` fires once the display is drawn

A sensor that is unknown (NaN, for example through a `timeout` filter) is shown as `--`. On a wake with
Wi-Fi and in always-on mode a sensor that gives no reading at all is shown that way after 10 s, so the
clock keeps running. A failed read of the `sht3xd` publishes nothing: add a `timeout` filter to the
sensors to see it on the display.

`deep_sleep.enter` does not need to wait for the display: the component finishes a running refresh
and powers the panel off during shutdown (ESPHome allows up to 5 s for that before deep sleep).
On USB the device must not sleep: `deep_sleep.prevent` when `is_battery_present()` is false.

## How it works

- Refreshes are lists of panel steps (register writes, busy waits, delays) that `loop()` advances;
  `loop()` is disabled while the panel is idle. A redraw requested while the panel is busy is drawn
  when it is done.
- Power-up: the first refresh is a full one (clear, white, content). After deep sleep: the old
  framebuffer is sent with the new one, so only changed segments flip.
- A failed I2C write or a busy timeout (5 s) sets a warning and makes the next refresh a full one; a
  successful refresh clears the warning.
- OTA screens (`ESP otA`, progress on the humidity digit, `donE Cya` or `Err otA`) are drawn blocking,
  because the OTA holds the main loop.

## Limitations

- The panel protocol and LUTs are captured from the stock firmware; nothing is documented by UltraChip.
- The battery divider ratio and the presence pin polarity differ between upstream sources: check
  *External power* (off on batteries) and *Battery voltage* against a multimeter on first boot.
- The display data kept across deep sleep lives in RTC memory, which a power cycle clears (the next
  boot draws a full refresh).

## License

The C++ code is GPLv3 like the rest of this repository's C++ code. It is based on code under this
license:

```
MIT License

Copyright (c) 2026 oxynatOr

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Running tests

```bash
pytest tests/shelly_ht_gen3/test_schema.py -v                          # schema tests
esphome compile tests/components/shelly_ht_gen3/test.esp32-idf.yaml   # compile test

# Display content, decoded from a fake I2C bus; starts the program itself
esphome compile tests/components/shelly_ht_gen3/test-fake-bus.host.yaml
pytest tests/shelly_ht_gen3/test_host_build.py --host-builds -v
```

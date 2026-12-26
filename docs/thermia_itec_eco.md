# thermia_itec_eco — Thermia iTec Eco heat pump

Monitor a Thermia iTec Eco heat pump (Danfoss DHP-AQ controller) locally, without Thermia Online,
from the heat pump's internal RS485 bus. The component listens to the traffic between the display
panel and the heat pump's boards and decodes temperatures, compressor and outdoor unit data, the
controller's outputs and the heating settings.

It can also act as the Thermia **Modbus room sensor** (086U9563) on the bus. The heat pump then
uses a room temperature from ESPHome (any sensor, for example one from Home Assistant) for room
compensation, and you can change the room setpoint and start a hot water top-up from Home
Assistant.

> The bus protocol is reverse-engineered, not documented by Thermia. The register map comes from
> community research: [ryckema/Thermia_itec](https://github.com/ryckema/Thermia_itec) (iTec XTR M
> and the iTec Eco profile) and [piotr-romanowski/thermia-bus-sniffer](https://github.com/piotr-romanowski/thermia-bus-sniffer)
> (iTec Eco 8, display firmware 2.3.0), with discussion in the
> [Home Assistant community thread](https://community.home-assistant.io/t/local-thermia-itec-integration-with-esphome-home-assistant/1024113).
> Values marked as unconfirmed below were observed but not cross-checked against the display.
> Use at your own risk; transmitting is off unless you configure it.

## Installation

```yaml
external_components:
  - source:
      type: git
      url: https://github.com/remcom/esphome-component
      ref: 2026.12.1
    components:
      - thermia_itec_eco
```

Requires ESPHome 2026.12.0 or newer. ESPHome 2026.12 stores small settings on the ESP32 as
single NVS entries, and going back to an older ESPHome resets them (esphome#22127): after such a
downgrade the `room_sensor` switch starts from its restore default (off), so the emulation stays
off until you turn it on again.

### Hardware

An ESP32 with an RS485 transceiver, for example the Waveshare ESP32-S3-RS485-CAN (RX GPIO18,
TX GPIO17, transceiver direction GPIO21). Connect it to the free RJ45 port on the heat pump's
controller board, next to the one the display uses (ports 122/123):

| RJ45 pins | Signal | Connect to |
|-----------|--------|------------|
| 1 + 2 | RS485 A | A |
| 3 + 4 | RS485 B | B |
| 5 + 6 | Ground / reference | GND (optional, recommended) |
| 7 + 8 | +12 V | **do not connect** |

Measure before connecting: pin 7 should be about +12 V against pin 5. Power the ESP separately
(USB). Compile-tested on ESP32 (ESP-IDF and Arduino) and host.

> **Check the cable, not only the colours.** A mirrored (rollover) cable, which is common with
> flat RJ45 cables, maps pin N to pin 9−N. The wires that would be A and B (pins 1 and 3) then
> land on +12 V and GND (pins 8 and 6). The symptom is a steady 9–12 V between "A" and "B" and a
> transceiver RX LED that stays lit while no frame is decoded. On a working bus the voltage
> between A and B stays small (under about 5 V) and keeps changing, and the RX LED flickers about
> every 4 seconds. With a mirrored cable the bus is on the brown (A, pin 1) and blue-white
> (B, pin 4) wires, and orange-white carries +12 V (T568B colours; in a T568A cable it is
green-white). If the LED flickers but no entity updates
> within a minute, swap A and B.

## Configuration

A complete device configuration: [`examples/thermia_itec_eco/thermia-itec-eco.yaml`](../examples/thermia_itec_eco/thermia-itec-eco.yaml).

The bus runs Modbus RTU at 9600 baud, 8E1. Listening needs only an RX pin; the room sensor
emulation also needs TX and, for a transceiver with a direction pin, the UART's `flow_control_pin`
(ESP32: the UART then drives DE/RE in hardware RS485 mode).

```yaml
uart:
  id: heat_pump_bus
  rx_pin: GPIO18
  tx_pin: GPIO17
  flow_control_pin: GPIO21
  baud_rate: 9600
  parity: EVEN

thermia_itec_eco:
  uart_id: heat_pump_bus
  # Optional: act as the Modbus room sensor
  room_sensor:
    temperature: living_room_temperature

sensor:
  - platform: homeassistant
    id: living_room_temperature
    entity_id: sensor.living_room_temperature

  - platform: thermia_itec_eco
    supply_temperature:
      name: Supply temperature
    outdoor_temperature:
      name: Outdoor temperature
    hot_water_temperature:
      name: Hot water temperature
    room_setpoint:
      name: Room setpoint
    compressor_frequency:
      name: Compressor frequency

binary_sensor:
  - platform: thermia_itec_eco
    compressor:
      name: Compressor
    defrost:
      name: Defrost
    hot_water_top_up:
      name: Hot water top-up

text_sensor:
  - platform: thermia_itec_eco
    operating_mode:
      name: Operating mode

# Controls (need room_sensor)
switch:
  - platform: thermia_itec_eco
    room_sensor:
      name: Room sensor emulation

number:
  - platform: thermia_itec_eco
    room_setpoint:
      name: Room setpoint request

button:
  - platform: thermia_itec_eco
    hot_water_top_up:
      name: Start hot water top-up
```

### Options

| Key | Default | Description |
|-----|---------|-------------|
| `uart_id` | — | UART bus, 9600 baud, 8E1. |
| `bus_timeout` | `30s` | Without a valid frame for this long the component sets a warning and its entities become unknown. `0s` disables it. |
| `heat_estimate` | — | Estimate water flow, heat output and COP (see below). |
| `room_sensor` | — | Emulate the Modbus room sensor (see below). |
| `room_sensor.temperature` | required | ID of the sensor that provides the room temperature (°C). |
| `room_sensor.timeout` | `1h` | Stop answering when `temperature` has not updated for this long, so the heat pump falls back to its heating curve instead of using a stale value. `0s` disables it. For a sensor of the `homeassistant` platform the time only runs while Home Assistant is disconnected: it sends changes only, so a temperature that stays the same for hours is still current. |

Each platform entry may set `thermia_itec_eco_id` when there is more than one hub.

### Entities

**Sensors** (`sensor` platform)

| Key | Unit | Source | Notes |
|-----|------|--------|-------|
| `supply_temperature` | °C | controller 0x02 | whole degrees |
| `outdoor_temperature` | °C | controller 0x02 | whole degrees |
| `hot_water_top_temperature` | °C | controller 0x02 | upper tank probe |
| `hot_water_temperature` | °C | controller 0x02 | |
| `room_temperature` | °C | room sensor 0x0A | from a real room sensor, or the value the emulation sends |
| `room_setpoint` | °C | display → room sensor | the controller's room setpoint |
| `target_supply_temperature` | °C | display → outdoor unit | 0 while there is no demand |
| `condenser_inlet_temperature` | °C | outdoor unit 0x1E | unconfirmed on the Eco |
| `condenser_outlet_temperature` | °C | outdoor unit 0x1E | unconfirmed on the Eco |
| `liquid_line_temperature` | °C | outdoor unit 0x1E | register 0x02; unconfirmed, see below |
| `discharge_gas_temperature` | °C | outdoor unit 0x1E | register 0x03, hot gas leaving the compressor; unconfirmed |
| `evaporator_temperature` | °C | outdoor unit 0x1E | register 0x04; unconfirmed, see below |
| `outdoor_unit_air_temperature` | °C | outdoor unit 0x1E | register 0x05, air at the outdoor unit (0.1 °C, unlike `outdoor_temperature`); unconfirmed |
| `compressor_temperature` | °C | outdoor unit 0x1E | register 0x06, compressor body; unconfirmed |
| `outdoor_unit_target_temperature` | °C | outdoor unit 0x1E | register 0x0A, the setpoint the outdoor unit regulates to; unconfirmed |
| `high_pressure` | bar | outdoor unit 0x1E | unconfirmed on the Eco; unknown while the compressor is idle |
| `compressor_frequency` | Hz | outdoor unit 0x1E | |
| `compressor_current` | A | outdoor unit 0x1E | |
| `outdoor_fan_speed` | rpm | outdoor unit 0x1E | |
| `expansion_valve_position` | steps | outdoor unit 0x1E | |
| `circulation_pump_speed` | % | display → controller | 5 % means stopped |
| `heating_curve`, `heating_curve_min`, `heating_curve_max` | –, °C, °C | settings page | see below |
| `curve_correction_plus_5`, `curve_correction_0`, `curve_correction_minus_5` | K | settings page | curve offsets at +5 / 0 / −5 °C outside |
| `heating_stop_temperature`, `setback_temperature`, `room_factor` | °C, °C, – | settings page | |
| `compressor_run_time` | h | counted by the component | see below |
| `compressor_starts`, `defrost_count` | – | counted by the component | see below |
| `water_flow` | m³/h | estimate | needs `heat_estimate` |
| `heat_output` | W | estimate | needs `heat_estimate` |
| `cop` | – | estimate | needs `heat_estimate` with `power` |
| `heat_energy` | kWh | estimate | total heat, for the energy dashboard; needs `heat_estimate` |
| `cop_day`, `cop_season` | – | estimate | need `heat_estimate` with `power` and `time_id` |

The counters start at 0 and are stored in flash, when the compressor starts or stops, at every defrost,
every hour of running and at a restart. A power cut loses at most the last hour of run time. What happens
while the ESP is off or the bus is silent is not counted.

The six refrigerant sensors (registers 0x02–0x06 and 0x0A) are named after the iTec Eco
profile of [ryckema/Thermia_itec](https://github.com/ryckema/Thermia_itec), which lists them as
candidates. Checked against two days of iTec Eco 5 captures from
[thermia-bus-sniffer](https://github.com/piotr-romanowski/thermia-bus-sniffer): discharge gas
(mean 32.7 °C running, 17.0 °C idle) and compressor temperature (29.8 / 19.3 °C) rise with the
compressor; register 0x04 drops below the outdoor air while it runs (5.0 vs 13.6 °C), which is
why it is called the evaporator here; register 0x02 stays close to the condenser water, hence
liquid line. Those two names are an inference from that behaviour, not from a source. The Eco 5
reports no pressure sensor (`high_pressure` stays at 0 or not available), so there is no
superheat.

The settings sensors come from the HEATING page the display writes to slave 0x0F. Without a
Thermia Online module it only does so when a setting is changed on the display, so these sensors
stay unknown until then (and after every reboot of the ESP).

**Binary sensors** (`binary_sensor` platform): `compressor`, `defrost`, `outdoor_fan`,
`circulation_pump` (water flow), `hot_water_valve` (reversing valve on hot water),
`immersion_heater_1`, `immersion_heater_2`, `external_aux_heater`, `hot_water_top_up` (a top-up
runs), `high_power` (setting, from the settings page), `room_sensor_active` (the emulated room sensor
answers the display's polls; needs `room_sensor`), `short_cycling` (see below).

**Text sensor** (`text_sensor` platform): `operating_mode` — what the display asks the outdoor
unit for: `Heating`, `Hot water`, `Cooling` (or `Unknown`). It keeps the last mode while the
compressor is idle and becomes `Unknown` after `bus_timeout`.

**Controls** (need `room_sensor`):

| Platform | Key | Description |
|----------|-----|-------------|
| `switch` | `room_sensor` | Turns the emulation on or off. Starts **off** (`restore_mode` `RESTORE_DEFAULT_OFF`): nothing is transmitted until you turn it on. Without this switch the emulation is always on. |
| `number` | `room_setpoint` | 10–30 °C. Shows the controller's room setpoint; setting it sends a setpoint request. |
| `button` | `hot_water_top_up` | Starts a hot water top-up (the immersion heater heats the tank, like TOP-UP on the display). |

**Climate** (`climate` platform, needs `room_sensor`): the heat pump as one thermostat, with the room
temperature, the room setpoint and what the heat pump is doing (heating, cooling, defrosting or idle; it is
idle for the room while it makes hot water).

```yaml
climate:
  - platform: thermia_itec_eco
    name: Heat pump
```

The setpoint works like the `room_setpoint` number: whole degrees from 10 to 30 °C, sent through the room
sensor emulation, and shown as the controller's setpoint again when the heat pump did not take it over. The
only mode is *heat*: the heat pump cannot be switched off from the bus.

### Short cycling

Many short runs wear out a compressor and cost efficiency. `short_cycling` turns on when the compressor
started more than `max_starts` times within `window`, and off when enough of those starts are longer ago:

```yaml
binary_sensor:
  - platform: thermia_itec_eco
    short_cycling:
      name: Short cycling
      max_starts: 4   # default, 1 to 20
      window: 1h      # default, up to 24h
```

The starts are not kept over a restart of the ESP.

### Heat output and COP

The heat pump measures the water temperature before and after the condenser, but not the flow. With a
flow factor for your installation the component estimates the heat output:

```yaml
thermia_itec_eco:
  # ...
  heat_estimate:
    flow_per_pump_percent: 0.03   # m³/h per % of circulation pump speed
    power: heat_pump_power        # W, optional: an energy meter on the heat pump, for the COP
    update_interval: 60s
    time_id: ha_time              # optional, for the COP per day and season
    season_start: "07-01"         # month-day a new season starts, default July 1

sensor:
  - platform: thermia_itec_eco
    water_flow:
      name: Water flow
    heat_output:
      name: Heat output
    cop:
      name: COP
    heat_energy:
      name: Heat energy
    cop_day:
      name: COP today
    cop_season:
      name: COP this season
```

Flow = pump speed × `flow_per_pump_percent` (0 when the pump stands still, at 5 %), heat output =
flow × 1160 × (condenser outlet − inlet). Both are averages of six samples per `update_interval`; heat
output is 0 while the compressor is off or defrosting. The COP is the heat divided by the electrical
power over the samples in which the compressor ran and used at least 100 W, and is unknown otherwise.

`cop_day` and `cop_season` divide all heat since midnight, or since the start of the season, by all
electricity in that time. Unlike `cop` they include standby, defrosting and the circulation pump, so they are
lower and closer to what the energy bill sees. They are unknown until 0.1 kWh was used. The season runs from
summer to summer by default, so that it holds one whole heating season.

The totals are stored every hour, at a restart and when a day or season ends; a power cut loses at most an
hour. Heat and electricity are only counted while the bus and the power sensor work, so both miss the same
time.

> These are estimates. A pump's flow is not proportional to its speed over the whole range and depends
> on the pipes, so the factor has to be calibrated: divide one real flow measurement (in m³/h) by the
> pump speed at that moment. Until then, use the values to compare days, not as absolute numbers. The
> condenser temperatures themselves are not confirmed on the Eco (see above).

## How it works

The display panel is the bus master and polls every slave about every 4 seconds:

| Slave | Role | What the component reads |
|-------|------|--------------------------|
| 0x02 | indoor I/O board | FC23: temperatures (reply), outputs and pump speed (request) |
| 0x0A | room sensor slot | FC23: room temperature (reply), room setpoint and top-up state (request) |
| 0x0F | settings / online module | FC16: settings pages |
| 0x1E | outdoor unit | FC04: refrigerant circuit (reply); FC16: target and mode (request) |

Replies carry no register address, so each reply is decoded against the display's preceding
request. Frames are found by their CRC, so noise and partial frames are skipped.

### Room sensor emulation

With `room_sensor` configured and the switch on, the component answers the display's poll of slot
0x0A like a Thermia Modbus room sensor: `0A 17 06 <room temperature ×10> <setpoint request>
<top-up request> <CRC>`. The display detects the sensor by itself and uses the temperature for
room compensation (the room factor setting decides how much).

- **Setpoint request:** like turning the dial on a real room sensor. The request is repeated until
  the display pushes the new setpoint back (at most 5 replies, about 20 s), then dropped with a
  warning in the log. The controller keeps the setpoint; turning the emulation off does not
  restore the old one. Without a current room temperature there is no reply to carry the request, so
  it is refused, and one that was still waiting is dropped, with a warning in the log.
- **Hot water top-up:** a one-shot request in a single reply. The `hot_water_top_up` binary sensor
  shows when the top-up runs. It cannot be stopped from the bus, only by changing the operating
  mode on the display.
- **Fail-safe:** no reply while the switch is off, while the room temperature is unknown, stale
  (`room_sensor.timeout`) or outside 0–40 °C. If another room sensor answers on the bus, the
  component never transmits again until it reboots, and sets a warning. A missing room temperature also
  sets a warning, and `room_sensor_active` goes off, so an automation can tell you that the heat pump is
  back on its outdoor curve.

When the replies stop, the display is expected to treat the room sensor as absent and heat on
the outdoor curve alone (how long it waits has not been measured).

## Scope / Limitations

- Developed against bus captures of an iTec Eco 5 and Eco 8 (display firmware 2.3.0); not
  verified on other models. The iTec XTR uses the same bus but partly different registers.
- Read-only for everything except the room sensor: settings, operating mode and hot water mode
  cannot be changed. That needs the Thermia Online session on slave 0x0F, which on the Eco is
  protected by a challenge–response that has not been reproduced.
- The settings page is only seen when the display sends it (see Entities).
- The emulated room sensor reply is sent from the main loop; the display waits about 145 ms for
  it, so a poll that may have been waiting for more than 100 ms because the loop was blocked gets no
  reply (the next poll follows 4 s later).
- `operating_mode` shows the mode request, not whether the compressor runs; use `compressor`.

## Running tests

```bash
pytest tests/thermia_itec_eco/test_schema.py -v                       # schema tests, no hardware
esphome compile tests/components/thermia_itec_eco/test.esp32-idf.yaml

# Integration tests: the host build listens to a fake bus on a pseudo-terminal (including a
# 30 s capture of a real iTec Eco 5) and is driven over the native API on port 6063
esphome compile tests/components/thermia_itec_eco/test.host.yaml
esphome compile tests/components/thermia_itec_eco/test-homeassistant.host.yaml
pytest tests/thermia_itec_eco/test_thermia_itec_eco.py \
    --thermia-itec-eco-build-dir=tests/components/thermia_itec_eco/.esphome/build -v
```

The capture excerpt in `tests/thermia_itec_eco/itec_eco5_capture.log` is from
thermia-bus-sniffer (MIT), shared by the heat pump's owner.

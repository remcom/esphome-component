# aqara_fp2 — Aqara FP2 presence sensor

Run ESPHome on an Aqara FP2 mmWave presence sensor. The component talks to the FP2's radar coprocessor
over its internal UART, configures it at boot (mounting position, sensitivity, detection grids and
zones) and publishes presence, motion, per-zone occupancy and live target positions. The FP2's
on-board accelerometer is supported too, so the radar can be told how the device is mounted.

> Work in progress: the radar protocol was reverse-engineered from the stock firmware. Expect rough
> edges, and keep a backup of the original flash before replacing the firmware.

## Installation

```yaml
external_components:
  - source:
      type: git
      url: https://github.com/remcom/esphome-component
      ref: 2026.12.1
    components:
      - aqara_fp2
```

Requires ESPHome 2026.12.0 or newer.

## Configuration

A complete device configuration: [`examples/aqara_fp2/aqara-fp2.yaml`](../examples/aqara_fp2/aqara-fp2.yaml).

The radar runs at 890000 baud, 8N1; the `uart` bus must have both TX and RX pins. At that speed
the default 256-byte receive buffer fills in 3 ms, so radar frames are lost whenever the main loop
stalls (an I2C timeout alone blocks it for 100 ms); give the bus a larger `rx_buffer_size`.

```yaml
uart:
  id: radar_uart
  tx_pin: GPIO17
  rx_pin: GPIO16
  baud_rate: 890000
  rx_buffer_size: 4096

i2c:
  id: internal_i2c
  scl: GPIO18
  sda: GPIO19

aqara_fp2:
  uart_id: radar_uart
  reset_pin: GPIO13
  mounting_position: wall
  presence_sensitivity: medium
  accel:
    i2c_id: internal_i2c
  zones:
    - sensitivity: high
      grid: |-
        . . X X X . . . . . . . . .
        . . X X X . . . . . . . . .
        . . X X X . . . . . . . . .
        . . . . . . . . . . . . . .
        . . . . . . . . . . . . . .
        . . . . . . . . . . . . . .
        . . . . . . . . . . . . . .
        . . . . . . . . . . . . . .
        . . . . . . . . . . . . . .
        . . . . . . . . . . . . . .
        . . . . . . . . . . . . . .
        . . . . . . . . . . . . . .
        . . . . . . . . . . . . . .
        . . . . . . . . . . . . . .

binary_sensor:
  - platform: aqara_fp2
    zone_1:
      presence:
        name: Sofa presence
      motion:
        name: Sofa motion
```

The pin numbers above are placeholders; use the ones of your FP2 board.

### Options

| Key | Default | Description |
|-----|---------|-------------|
| `uart_id` | — | UART bus connected to the radar (890000 baud, TX and RX required) |
| `reset_pin` | — | Radar reset pin; pulsed low for 100 ms at boot (with `accel:`, once the accelerometer has its first reading) |
| `mode` | `zone_detection` | What the radar does: `zone_detection`, `fall_detection` or `sleep`, see [Fall detection and sleep](#fall-detection-and-sleep) |
| `ai_person_detection` | `true` | The radar's filter that tells people from other movement (`zone_detection` only). While it is on, the radar uses the highest presence sensitivity and refuses another one, which the log shows; set `false` to choose the sensitivity yourself |
| `mounting_position` | `wall` | `wall`, `left_corner` or `right_corner` |
| `left_right_reverse` | `false` | Swap left and right in the radar's coordinate system |
| `presence_sensitivity` | `medium` | Global presence sensitivity: `low`, `medium` or `high` |
| `interference_grid` | — | Grid of cells the radar ignores (fans, curtains, …) |
| `exit_grid` | — | Grid of entrance/exit cells |
| `edge_grid` | — | Grid of cells outside the room: nobody is tracked there |
| `zones` | — | Up to 30 detection zones, each with `grid` and `sensitivity` (default `medium`). Leave `grid` out for a zone that is drawn with [numbers](#zones-from-home-assistant). Zone entities go on the `binary_sensor` platform as `zone_1`, `zone_2`, … in the order of this list |
| `fall_sensitivity`, `ceiling_height`, `bed` | — | Only for the other modes, see [Fall detection and sleep](#fall-detection-and-sleep) |
| `target_update_interval` | `0ms` | Least time between two published positions of a target. The radar reports several times per second, which fills Home Assistant's history; `1s` is plenty for a map. `target_count`, `has_target` and a target that appears or disappears are never delayed |
| `motion_timeout` | `30s` | Turn the `motion` binary sensors off when no movement event arrived for this long, see [Presence and motion](#presence-and-motion); `0s` keeps them on until leave or empty |
| `radar_timeout` | `60s` | Mark the radar lost when it sends nothing for this long, see [Radar watchdog](#radar-watchdog); `0s` disables |
| `accel` | — | On-board accelerometer: `i2c_id`, `address` (default `0x27`). Sampled every 100 ms |

### Grids

A grid is 14 rows of 14 cells: `X` marks an active cell, `.` or `-` an inactive one; spaces are
ignored. The 14×14 area maps to rows 0–13 and columns 2–15 of the radar's native 20×16 map.

![A grid of 14 by 14 cells with zone_1 from a YAML grid and zone_2 from corner numbers](images/aqara_fp2_zones.svg)

`zone_1` is the `grid` from the example above; `zone_2` is drawn with
[numbers](#zones-from-home-assistant).

### Zones from Home Assistant

With the `number` platform a zone can be moved and resized without a new firmware, like the zones of
the `ld2450` component:

```yaml
aqara_fp2:
  # ...
  zones:
    - sensitivity: medium   # no grid: drawn with the numbers

number:
  - platform: aqara_fp2
    zone_1:                 # zone_1 … zone_30
      x1:
        name: Sofa X1
      y1:
        name: Sofa Y1
      x2:
        name: Sofa X2
      y2:
        name: Sofa Y2
```

(`x1`, `y1`) and (`x2`, `y2`) are two opposite corners of a rectangle, both included, in any order.
They count **grid cells**, not millimetres as on the `ld2450`: X 1–14 from left to right and Y 1–14 from
top to bottom, exactly as in a `grid`. A cell is about 0.5 m. How the target coordinates map to cells
has not been confirmed for every mounting position, so find the cells by walking around and watching
the zone's `presence`.

- A corner value of `0` means no zone: its `presence` and `motion` are unknown.
- The change is sent one second after the last number was set, without restarting the radar. The zone
  then starts as not occupied until the radar reports otherwise.
- The numbers are stored and from then on replace the zone's `grid`, also after a restart. A `grid` is
  the starting point; next to numbers it has to be a rectangle. Use a `grid` without numbers for other
  shapes.
- The number of zones is fixed by `zones:`. Add a few without a `grid` to have spare ones.

The interference, entrance/exit and edge grids can be drawn the same way:

```yaml
number:
  - platform: aqara_fp2
    interference_area:   # instead of interference_grid
      x1:
        name: Interference X1
      # y1, x2, y2
    exit_area:           # instead of exit_grid
      # x1, y1, x2, y2
    room_area:           # instead of edge_grid: the room itself, everything around it is edge
      # x1, y1, x2, y2
```

`room_area` is the inside, because the edge of a room is a frame and not a rectangle: with corners 3, 1 and
12, 10 nobody is tracked left of column 3, right of column 12 or below row 10. A `0` in `room_area` means the
whole area. The areas are stored like the zones; a grid next to the numbers has to be a rectangle (for
`edge_grid`: leave one free). Each is one rectangle; use the grids for several fans or doors.

Changing a zone while the radar runs follows what the stock firmware does, but has been tested against
a simulated radar only.

### Entities

All entities use `platform: aqara_fp2`. Accelerometer entities require the `accel:` block.

```yaml
binary_sensor:
  - platform: aqara_fp2
    presence:
      name: Presence
    motion:
      name: Motion
    has_target:
      name: Has target
    zone_1:             # zone_1 … zone_30, each with presence and motion
      presence:
        name: Sofa presence
    fall:               # mode: fall_detection
      name: Fall
    vibration:          # accelerometer
      name: Vibration

event:
  - platform: aqara_fp2
    movement:           # event types: enter, leave, approach, away
      name: Movement
    zone_1:             # zone_1 … zone_30, with the same event types
      movement:
        name: Sofa movement

sensor:
  - platform: aqara_fp2
    target_count:
      name: Target count
    radar_temperature:
      name: Radar temperature
    target_1:           # target_1 … target_5, each with x, y, z (mm), speed (mm/s) and classification
      x:
        name: Target 1 X
      y:
        name: Target 1 Y
      classification:   # the radar's raw value, 0 = person
        name: Target 1 type
    heart_rate:         # mode: sleep
      name: Heart rate
    breathing_rate:     # mode: sleep
      name: Breathing rate
    tilt_angle:         # accelerometer, degrees from vertical
      name: Tilt angle

text_sensor:
  - platform: aqara_fp2
    radar_version:
      name: Radar version
    target_1:           # target_1 … target_5: sitting, standing or none
      posture:
        name: Target 1 posture
    sleep_state:        # mode: sleep
      name: Sleep state
    orientation:        # accelerometer
      name: Orientation

switch:
  - platform: aqara_fp2
    location_report:
      name: Report targets

select:
  - platform: aqara_fp2
    presence_sensitivity:   # low, medium, high
      name: Presence sensitivity
    zone_1:                 # zone_1 … zone_30
      sensitivity:
        name: Sofa sensitivity

button:
  - platform: aqara_fp2
    restart_radar:      # pulses reset_pin and reconfigures the radar
      name: Restart radar
    reset_presence:     # nobody is here: forget the people the radar still tracks
      name: Reset presence
```

`reset_presence` tells the radar that the area is empty, for when it keeps seeing somebody who left (a
"ghost"). Somebody who is there is found again when they move. It does nothing before the radar is
configured; the log then says so.

`posture` and `classification` are what the radar reports for each target, and should be taken as a hint. Other
users of the same radar found that it goes back to *standing* after a few seconds while somebody is still
seated, and that `classification` does not reliably separate people from pets.

`restart_radar` resets the radar through `reset_pin` and sends the configuration again on its first
heartbeat; without a `reset_pin` it only reconfigures. Pressing it with the log open shows the
radar's start-up, which otherwise happens before a log client can connect.

The `select` entities change the sensitivity without a new firmware. The choice is stored and from then
on replaces `presence_sensitivity` or the zone's `sensitivity` in the configuration, also after a
restart. If the radar does not acknowledge a change, the select goes back to the last value the radar
did acknowledge.

### Presence and motion

`presence` and the zone `presence` sensors are the radar's own occupancy states. The radar has no
motion state: it reports movement events (someone enters, leaves, approaches or walks away). The
`movement` event entity fires on each of them. The `motion` binary sensor is derived from those
events: it turns on with every event except leave, and off on a leave event, when `presence`
clears, or when no event arrived for `motion_timeout`. Zone `motion` works the same way with the
radar's per-zone events: it turns on when somebody enters or moves in the zone, and off on leave, when
the zone's presence clears or after `motion_timeout`. The zone `movement` event entities report enter,
leave, approach and away for that zone; somebody who approaches or walks away is seen by the zone but does
not count as motion in it.

The event names follow the Aqara FP1, which numbers its events the same way; only enter (0),
leave (1), approach (6) and away (7) have been seen. Other values are logged at debug level.

Target positions, `target_count` and `has_target` come from location reports: while location
reporting is off they are unknown. Without a `location_report` switch it is always on; with one,
the switch's `restore_mode` (default `RESTORE_DEFAULT_ON`: on, unless it was switched off before
the restart) decides the state at boot. If the radar does not acknowledge a change, the switch goes
back to the last state the radar did acknowledge.

### Fall detection and sleep

The radar has three firmware modes and runs one at a time. `zone_detection` is the normal one, with zones,
grids and postures. The other two are chosen with `mode`:

```yaml
aqara_fp2:
  # ...
  mode: fall_detection
  fall_sensitivity: medium   # low, medium, high
  ceiling_height: 2.6m       # height of the sensor, 1.5 to 4 m

binary_sensor:
  - platform: aqara_fp2
    fall:
      name: Fall
```

```yaml
aqara_fp2:
  # ...
  mode: sleep
  bed:
    width: 2m                # 0.5 to 4 m, default 2m
    length: 2m               # 0.5 to 4 m, default 2m
    position: center         # center, side_1 or side_2: the bed is next to the sensor's middle
    mattress_height: 50cm    # optional

sensor:
  - platform: aqara_fp2
    heart_rate:
      name: Heart rate
    breathing_rate:
      name: Breathing rate

text_sensor:
  - platform: aqara_fp2
    sleep_state:             # awake, light, deep, none (nobody in bed) or unknown
      name: Sleep state
```

`fall_sensitivity` is `medium` by default; without `ceiling_height` or `mattress_height` the radar keeps its own
value. Zones, grids and zone entities cannot be combined with these
modes. The radar restarts itself when the mode changes; the component waits for that and then sends the
configuration. When it does not come up in the chosen mode after three attempts, the component has a warning.

`heart_rate` and `breathing_rate` are only published while the radar is fully confident of them and
somebody is in bed, and become unknown after a minute without a value.

> **Not a medical or safety device.** Both modes are written from what others found out about the radar's
> protocol, not from documentation by Aqara. Do not rely on them to notice a fall. Fall detection is
> probably meant for a sensor on the ceiling, and which side of the bed `side_1` and `side_2` are is not
> known: try both.

## How it works

The radar sends a heartbeat (its firmware version) once it is up. On the heartbeat the component
sends the configuration, one write at a time: each write waits for the radar's acknowledgement
(500 ms) and is sent at most 3 times. If a write is not acknowledged, the component sets a warning
and starts the configuration again on the next heartbeat instead of continuing with a
half-configured radar. Nothing is sent before the first heartbeat.

Reports from the radar are acknowledged and published. When the radar asks for the device
orientation and tilt, the component answers right away with the accelerometer's readings, or
"upright, 0°" when no `accel:` is configured.

The radar asks for its tilt only once, about a second after it starts, and keeps that answer: with a
wrong tilt it sends no presence or motion reports and its target coordinates are off, while target
tracking itself seems to work. With `accel:` and `reset_pin`, the boot reset therefore waits until
the accelerometer has its first reading (at most 5 s). The `restart_radar` button runs the start-up
again.

### Radar watchdog

When the radar sends nothing for `radar_timeout`, the component sets a warning, marks the radar
entities unknown and sends the configuration again on the next heartbeat.

A radar that resets on its own and is back sooner is recognised by what it only does when it starts: it asks
for the mounting tilt and reports its mode. When one of these comes more than 5 s after the configuration was
sent, the component logs a warning and configures the radar again. This has been tested against a simulated
radar only.

How often the radar sends its heartbeat while nothing happens in the room has not been confirmed
on hardware yet. If the warning shows up in an empty room although the radar works, raise
`radar_timeout` or set it to `0s`.

## Scope / Limitations

- Radar frames longer than 96 bytes (for example thermal data, which the stock start-up sequence
  enables) are checked and acknowledged but not processed.
- The accelerometer is sampled at a fixed 100 ms: the stock firmware's orientation and vibration
  logic counts samples and assumes that rate. A failed read skips that sample; the component only
  sets a warning after 10 failed reads in a row (1 s). ESP-IDF still logs each I2C timeout itself
  (`i2c.master: I2C bus is still busy but software timeout detected`).

## Running tests

```bash
pytest tests/aqara_fp2/test_schema.py -v                       # schema tests, no hardware
esphome compile tests/components/aqara_fp2/test.esp32-idf.yaml

# Integration tests: the host builds talk to a fake radar on a pseudo-terminal
esphome compile tests/components/aqara_fp2/test.host.yaml
esphome compile tests/components/aqara_fp2/test-location-off.host.yaml
esphome compile tests/components/aqara_fp2/test-fall.host.yaml
esphome compile tests/components/aqara_fp2/test-sleep.host.yaml
pytest tests/aqara_fp2/test_aqara_fp2.py --aqara-fp2-build-dir=tests/components/aqara_fp2/.esphome/build -v
```

`test-accel.host.yaml` (accelerometer on host I2C) only validates on Linux; `script/clang-tidy.sh`
skips it on other systems.

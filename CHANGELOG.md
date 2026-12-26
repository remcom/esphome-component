# Changelog

Releases are tagged `<year>.<month>.<patch>`, after the ESPHome release they are built for. The full notes
of each release are on [GitHub](https://github.com/remcom/esphome-component/releases).

## 2026.12.1 (2026-12-26)

### Before you upgrade

- **`sunspec`:** with direct write-back (`power_limit_register`) set the new `power_limit_multiply` to the
  register's scale. Solis register 3051 counts in 0.01 %, so it needs `100`; without it a limit of 50 % was
  written as 0.5 %. The recommended `power_limit_number_id` is not affected.
- **`shelly_ht_gen3`:** the clock shows `Lo` when the battery is at or below 10 % (`low_level: 0` turns it
  off). An `on_update` lambda that blanks the clock also blanks this warning; check `is_battery_low()` first.

### Fixed

- `aqara_fp2`: a zone's `motion` no longer turns on when somebody leaves it.
- `aqara_fp2`: a write the radar refuses is logged, and a refused change from Home Assistant is undone.
- `sunspec`: direct write-back can use the register's own scale (`power_limit_multiply`).
- `thermia_itec_eco`: setpoint and hot water requests are refused without a current room temperature, and
  dropped when they cannot be sent within a minute. They used to be carried out whenever the temperature came
  back, possibly hours later.
- `thermia_itec_eco`: a Home Assistant room temperature that stays the same for more than `timeout` no longer
  stops the room sensor emulation; when the emulation does stop, the component has a warning.
- `respeaker_lite`: an XMOS that does not answer 3 s after boot is asked four more times before the component
  fails.
- `shelly_ht_gen3`: unknown readings are shown as `--` and no longer freeze the clock; temperatures from 100 °F
  are shown correctly.
- `shelly_ht_gen3`: wakes without Wi-Fi show a fresh reading instead of the previous one.

### Added

- `aqara_fp2`: zones that can be drawn from Home Assistant with `x1`/`y1`/`x2`/`y2` numbers.
- `aqara_fp2`: `target_update_interval`, sensitivity selects for the whole area and per zone, and detection of
  a radar that restarted by itself.
- `aqara_fp2`: `reset_presence` button, zone enter/leave events, posture and classification per target, and
  numbers for the interference, exit and room areas.
- `aqara_fp2`: fall detection and sleep tracking (`mode`). Not tested on a real FP2 yet.
- `grid_meter`: `frequency` input, `client_connected` and `data_valid` binary sensors.
- `immich`: several albums, people, favourites, `immich.set_album`, and the photo's date and place as text
  sensors. `immich.next_image` during a download is no longer lost.
- `immich`: photos of this day in earlier years (`on_this_day`) and a date range (`taken_after`,
  `taken_before`).
- `shelly_ht_gen3`: low battery warning (`low_level`, `low_battery`), `temperature_min_change`,
  `humidity_min_change` and `reading_timeout`.
- `sunspec`: `apparent_power`, `reactive_power`, `power_factor` and `fault` inputs, `default_revert_timeout`,
  `restore_full_power_after`, and entities for the active limit and connected clients.
- `sunspec`: power per string (`strings`, SunSpec Model 160), and a warning when the inverter uses another limit
  than requested (`power_limit_feedback`, `limit_mismatch`).
- `thermia_itec_eco`: `climate` entity, heat energy, COP per day and per season, and a warning for short cycling.
- `thermia_itec_eco`: compressor run time, starts and defrost counters, estimated water flow, heat output and
  COP, and the `room_sensor_active` binary sensor.
- Example configurations for every component in `examples/`.

## 2026.12.0 (2026-12-22)

New components `aqara_fp2`, `immich`, `respeaker_lite`, `shelly_ht_gen3` and `thermia_itec_eco`; per-phase
power watchdog in `grid_meter`; retried limit writes in `sunspec`; `allowed_ips` for both. Requires ESPHome
2026.12.0. [Release notes](https://github.com/remcom/esphome-component/releases/tag/2026.12.0)

## 2026.10.0 (2026-10-20)

`grid_meter` and `sunspec` on ESPHome's socket layer (ESP8266 and RP2040 too), revert timeout and write
validation in `sunspec`. [Release notes](https://github.com/remcom/esphome-component/releases/tag/2026.10.0)

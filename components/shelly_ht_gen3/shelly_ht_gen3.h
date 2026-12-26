#pragma once

// Reworked from oxynatOr/esphome-shelly_ht_gen3 and oxynatOr/esphome-uc8119 (MIT License,
// Copyright (c) 2026 oxynatOr); not a copy: see docs/shelly_ht_gen3.md for the changes
// and the license text.

#include "esphome/components/i2c/i2c.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"

#include "uc8119.h"

#ifdef USE_BINARY_SENSOR
#include "esphome/components/binary_sensor/binary_sensor.h"
#endif
#ifdef USE_SHELLY_HT_GEN3_BATTERY
#include "esphome/components/output/binary_output.h"
#include "esphome/components/voltage_sampler/voltage_sampler.h"
#endif
#ifdef USE_TIME
#include "esphome/components/time/real_time_clock.h"
#endif
#ifdef USE_OTA_STATE_LISTENER
#include "esphome/components/ota/ota_backend.h"
#endif

#include <cstdint>

namespace esphome::shelly_ht_gen3 {

enum SegmentFont : uint8_t {
  SEGMENT_FONT_SEG7ALPHA = 0,  ///< Every letter differs from every digit
  SEGMENT_FONT_CLASSIC = 1,    ///< Traditional 7-segment letters (O = 0, S = 5)
};

enum TemperatureUnit : uint8_t {
  TEMPERATURE_UNIT_CELSIUS = 0,
  TEMPERATURE_UNIT_FAHRENHEIT = 1,
};

enum TimeFormat : uint8_t {
  TIME_FORMAT_24H = 0,
  TIME_FORMAT_12H = 1,
};

enum AmPmIndicator : uint8_t {
  AM_PM_INDICATOR_NONE = 0,
  AM_PM_INDICATOR_LEADING_ZERO = 1,  ///< AM 08:30, PM  8:30
  AM_PM_INDICATOR_ARROW = 2,         ///< Arrow icon on for PM
};

enum Icon : uint8_t {
  ICON_FROST = 0,
  ICON_HEATING,
  ICON_VENTILATOR,
  ICON_BLUETOOTH,
  ICON_GLOBE,
  ICON_CALENDAR,
  ICON_ARROW,
  ICON_COUNT,
};

/// Segment numbers of one digit, in segment order A-G
struct DigitMap {
  uint8_t a, b, c, d, e, f, g;
};

// Segment map of the Shelly H&T Gen3 panel
static constexpr DigitMap DIGIT_CLOCK_1 = {12, 26, 32, 28, 19, 17, 29};
static constexpr DigitMap DIGIT_CLOCK_2 = {13, 23, 35, 37, 36, 24, 34};
static constexpr DigitMap DIGIT_CLOCK_3 = {14, 18, 44, 131, 40, 22, 39};
static constexpr DigitMap DIGIT_CLOCK_4 = {8, 7, 9, 11, 30, 15, 10};
static constexpr DigitMap DIGIT_BIG_1 = {41, 129, 128, 43, 21, 20, 42};
static constexpr DigitMap DIGIT_BIG_2 = {95, 91, 92, 94, 96, 127, 93};
static constexpr DigitMap DIGIT_BIG_3 = {89, 85, 51, 87, 88, 90, 86};
static constexpr DigitMap DIGIT_HUMIDITY_1 = {55, 58, 61, 62, 60, 57, 59};
static constexpr DigitMap DIGIT_HUMIDITY_2 = {74, 76, 75, 72, 71, 56, 73};
static constexpr DigitMap DIGIT_UNIT = {53, 79, 84, 81, 77, 54, 78};

/// Battery bars 1-4, then the frame
static constexpr uint8_t SEGMENT_BATTERY[5] = {4, 3, 2, 1, 0};
static constexpr uint8_t SEGMENT_SIGNAL[4] = {6, 16, 25, 33};
static constexpr uint8_t SEGMENT_COLON = 38;
static constexpr uint8_t SEGMENT_DECIMAL_POINT = 50;
static constexpr uint8_t SEGMENT_DEGREE = 52;
static constexpr uint8_t SEGMENT_PERCENT = 83;
/// Indexed by Icon
static constexpr uint8_t SEGMENT_ICONS[ICON_COUNT] = {27, 47, 48, 45, 46, 49, 5};

/// Below this temperature the frost icon is on (unless an icon sensor drives it)
static constexpr float FROST_TEMPERATURE = 3.0f;
/// Battery divider settle time before sampling
static constexpr uint32_t BATTERY_SETTLE_MS = 10;
/// Time for the first reading of a wake with Wi-Fi; after it the display shows dashes instead of nothing
static constexpr uint32_t FIRST_READING_TIMEOUT_MS = 10000;
/// A low battery is no longer low once it is this far above the threshold (%)
static constexpr float BATTERY_LOW_HYSTERESIS = 5.0f;
/// Temperature or humidity without a reading, shown as dashes
static constexpr int READING_UNKNOWN = INT16_MIN;
/// System clock before 2024-01-01: never synced
static constexpr time_t CLOCK_VALID_AFTER = 1704067200;

/**
 * @brief Shelly H&T Gen3: segment e-paper (UC8119 over I2C) showing temperature, humidity,
 * clock, Wi-Fi signal, battery and icons, plus battery monitoring and deep sleep support.
 *
 * Reworked from oxynatOr/esphome-shelly_ht_gen3 and oxynatOr/esphome-uc8119 (MIT).
 */
class ShellyHTGen3 : public PollingComponent,
                     public i2c::I2CDevice
#ifdef USE_OTA_STATE_LISTENER
    ,
                     public ota::OTAGlobalStateListener
#endif
{
 public:
  ShellyHTGen3(GPIOPin *reset_pin, GPIOPin *busy_pin, sensor::Sensor *temperature_sensor,
               sensor::Sensor *humidity_sensor)
      : panel_(this, reset_pin, busy_pin), temperature_sensor_(temperature_sensor), humidity_sensor_(humidity_sensor) {}

  void setup() override;
  void loop() override;
  void update() override;
  void dump_config() override;
  bool teardown() override;
  void on_powerdown() override;
  // After the input sensors (and the battery presence binary sensor)
  float get_setup_priority() const override { return setup_priority::PROCESSOR; }

#ifdef USE_OTA_STATE_LISTENER
  void on_ota_global_state(ota::OTAState state, float progress, uint8_t error, ota::OTAComponent *component) override;
#endif

  void set_enable_pin(GPIOPin *pin) { this->panel_.set_enable_pin(pin); }
  void set_full_update_every(uint32_t count) { this->panel_.set_full_update_every(count); }
  void set_ghost_clear_interval(uint32_t ms) { this->panel_.set_ghost_clear_interval(ms); }
  void set_font(SegmentFont font) { this->font_ = font; }
  void set_temperature_unit(TemperatureUnit unit) { this->temperature_unit_ = unit; }
  void set_time_format(TimeFormat format) { this->time_format_ = format; }
  void set_am_pm_indicator(AmPmIndicator indicator) { this->am_pm_indicator_ = indicator; }
  void set_wifi_update_every(uint32_t count) { this->wifi_update_every_ = count; }
  void set_reading_timeout(uint32_t ms) { this->reading_timeout_ = ms; }
  /// Smallest changes that redraw the display (0.1 °C and %)
  void set_min_change(int temperature, int humidity) {
    this->temperature_min_change_ = temperature;
    this->humidity_min_change_ = humidity;
  }
  void set_wifi_signal_sensor(sensor::Sensor *sensor) { this->wifi_signal_sensor_ = sensor; }
#ifdef USE_TIME
  void set_time(time::RealTimeClock *time) { this->time_ = time; }
#endif
#ifdef USE_BINARY_SENSOR
  void set_icon_sensor(Icon icon, binary_sensor::BinarySensor *sensor) { this->icon_sensors_[icon] = sensor; }
  void set_external_power_binary_sensor(binary_sensor::BinarySensor *sensor) {
    this->external_power_binary_sensor_ = sensor;
  }
  void set_low_battery_binary_sensor(binary_sensor::BinarySensor *sensor) { this->low_battery_binary_sensor_ = sensor; }
#endif
#ifdef USE_SHELLY_HT_GEN3_BATTERY
  void set_battery(voltage_sampler::VoltageSampler *adc, binary_sensor::BinarySensor *presence,
                   output::BinaryOutput *power_enable) {
    this->battery_adc_ = adc;
    this->battery_presence_ = presence;
    this->battery_power_enable_ = power_enable;
  }
  void set_battery_divider(float divider) { this->battery_divider_ = divider; }
  void set_battery_voltage_range(float empty, float full) {
    this->battery_empty_voltage_ = empty;
    this->battery_full_voltage_ = full;
  }
  /// Battery level in % at which the display warns, 0 = never
  void set_battery_low_level(float level) { this->battery_low_level_ = level; }
  void set_battery_update_interval(uint32_t ms) { this->battery_update_interval_ = ms; }
#endif
  void set_battery_voltage_sensor(sensor::Sensor *sensor) { this->battery_voltage_sensor_ = sensor; }
  void set_battery_level_sensor(sensor::Sensor *sensor) { this->battery_level_sensor_ = sensor; }

  /// Fires after the framebuffer is built and before it is drawn (lambdas can change it)
  template<typename F> void add_on_update_callback(F &&callback) {
    this->update_callback_.add(std::forward<F>(callback));
  }
  /// Fires on a wake without Wi-Fi once the display is drawn
  template<typename F> void add_on_ready_callback(F &&callback) {
    this->ready_callback_.add(std::forward<F>(callback));
  }

  // Display API for lambdas (on_update)
  void show_temperature(float celsius, bool fahrenheit = false);
  void show_humidity(int humidity);
  void show_time(int hours, int minutes);
  /// Up to 3 characters on the temperature digits
  void show_text_big(const char *text);
  /// Up to 4 characters on the clock digits
  void show_text_clock(const char *text);
  void show_battery(uint8_t bars);
  void show_signal(uint8_t bars);
  void show_icon(Icon icon, bool on) { this->panel_.set_segment(SEGMENT_ICONS[icon], on); }
  void show_colon(bool on) { this->panel_.set_segment(SEGMENT_COLON, on); }
  void show_decimal_point(bool on) { this->panel_.set_segment(SEGMENT_DECIMAL_POINT, on); }
  void show_degree(bool on) { this->panel_.set_segment(SEGMENT_DEGREE, on); }
  void show_percent(bool on) { this->panel_.set_segment(SEGMENT_PERCENT, on); }
  void show_unit(char c) { this->write_digit_(DIGIT_UNIT, this->encode_(c)); }

  /// Redraw on the next update, with a full (ghost-clearing) refresh
  void request_full_refresh();
  /// Battery presence pin; false without `battery:` (always-on)
  bool is_battery_present() const;
  /// Battery at or below `low_level`: the clock shows "Lo"
  bool is_battery_low() const { return this->battery_low_; }
  bool is_wifi_skipped() const { return this->wifi_skipped_; }
  bool is_deep_sleep_mode() const { return this->deep_sleep_mode_; }

 protected:
  void check_and_update_();
  /// Readings to show, in 0.1 °C and %; false to wait for the first one
  bool get_readings_(int &temperature, int &humidity) const;
  static bool reading_changed(int value, int shown, int min_change);
  void show_unknown_temperature_();
  void show_unknown_humidity_();
  void set_battery_low_(bool low);
  /// Draws the framebuffer when the panel is free; otherwise draws it once the panel is done
  void commit_();
  /// Draws the framebuffer and waits for the panel (OTA screens: the loop is not running)
  void commit_blocking_();
  void write_digit_(const DigitMap &digit, uint8_t code);
  void write_number_(const DigitMap &digit, int number);
  void write_text_(const DigitMap *const *digits, size_t count, const char *text);
  uint8_t encode_(char c) const;
  bool icon_state_(Icon icon, bool fallback) const;
  void read_battery_();
  void decide_wifi_();
  static bool get_system_time(int &hour, int &minute);

  UC8119 panel_;
  sensor::Sensor *temperature_sensor_;
  sensor::Sensor *humidity_sensor_;
  sensor::Sensor *wifi_signal_sensor_{nullptr};
#ifdef USE_TIME
  time::RealTimeClock *time_{nullptr};
#endif
#ifdef USE_BINARY_SENSOR
  binary_sensor::BinarySensor *icon_sensors_[ICON_COUNT]{};
  binary_sensor::BinarySensor *external_power_binary_sensor_{nullptr};
  binary_sensor::BinarySensor *low_battery_binary_sensor_{nullptr};
#endif
#ifdef USE_SHELLY_HT_GEN3_BATTERY
  voltage_sampler::VoltageSampler *battery_adc_{nullptr};
  binary_sensor::BinarySensor *battery_presence_{nullptr};
  output::BinaryOutput *battery_power_enable_{nullptr};
  float battery_divider_{2.263f};
  float battery_empty_voltage_{4.0f};
  float battery_full_voltage_{6.0f};
  float battery_low_level_{0.0f};
  uint32_t battery_update_interval_{15000};
  uint32_t battery_last_read_ms_{0};
  bool battery_read_once_{false};
  /// Battery read in progress; drawing waits for it, so the first draw of a wake shows the battery
  bool battery_pending_{false};
#endif
  sensor::Sensor *battery_voltage_sensor_{nullptr};
  sensor::Sensor *battery_level_sensor_{nullptr};
  /// Last battery level in %, NaN until read
  float battery_level_{NAN};
  bool battery_low_{false};

  LazyCallbackManager<void()> update_callback_;
  LazyCallbackManager<void()> ready_callback_;

  SegmentFont font_{SEGMENT_FONT_SEG7ALPHA};
  TemperatureUnit temperature_unit_{TEMPERATURE_UNIT_CELSIUS};
  TimeFormat time_format_{TIME_FORMAT_24H};
  AmPmIndicator am_pm_indicator_{AM_PM_INDICATOR_ARROW};
  uint32_t wifi_update_every_{5};
  uint32_t reading_timeout_{2000};
  int temperature_min_change_{1};
  int humidity_min_change_{1};
  /// The first reading did not come in time
  bool reading_timed_out_{false};
  bool deep_sleep_mode_{false};
  bool wifi_skipped_{false};
  bool ota_active_{false};
  /// A redraw waits for the panel to finish the previous one
  bool commit_pending_{false};
  /// on_ready fires when the panel is done
  bool ready_pending_{false};

  // What the panel shows (or will once the refresh is done); -1000 = nothing yet
  int shown_temperature_{-1000};  ///< 0.1 °C
  int shown_humidity_{-1};
  int shown_hour_{-1};
  int shown_minute_{-1};
  int shown_signal_bars_{-1};
  int shown_battery_bars_{-1};
  bool shown_battery_low_{false};
  uint8_t shown_icons_{0};
};

}  // namespace esphome::shelly_ht_gen3

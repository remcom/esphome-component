#include "shelly_ht_gen3.h"
#include "seg7_font.h"

#include "esphome/core/application.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <sys/time.h>

#ifdef USE_ESP32
#include <esp_attr.h>
#include <esp_idf_version.h>
#include <esp_sleep.h>
#endif
#ifdef USE_DEEP_SLEEP
#include "esphome/components/deep_sleep/deep_sleep_component.h"
#endif
#ifdef USE_WIFI
#include "esphome/components/wifi/wifi_component.h"
#endif

namespace esphome::shelly_ht_gen3 {

ESPHOME_LOG_TAG(TAG, "shelly_ht_gen3");

/// Kept across deep sleep, so a wake without Wi-Fi can draw before the sensor has read
struct DisplayRtcState {
  uint32_t magic;
  uint32_t wake_count;
  int16_t temperature;  ///< 0.1 °C, or READING_UNKNOWN
  int16_t humidity;
  bool battery_low;
};
static constexpr uint32_t DISPLAY_RTC_MAGIC = 0x53540000 | sizeof(DisplayRtcState);

#ifdef USE_ESP32
static RTC_DATA_ATTR DisplayRtcState rtc_display_state;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
#else
static DisplayRtcState rtc_display_state;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
#endif

static bool rtc_state_valid() { return rtc_display_state.magic == DISPLAY_RTC_MAGIC; }

// ── Battery ───────────────────────────────────────────────────

bool ShellyHTGen3::is_battery_present() const {
#ifdef USE_SHELLY_HT_GEN3_BATTERY
  return this->battery_presence_->has_state() && this->battery_presence_->state;
#else
  return false;
#endif
}

void ShellyHTGen3::read_battery_() {
#ifdef USE_SHELLY_HT_GEN3_BATTERY
  bool present = this->is_battery_present();
  if (this->external_power_binary_sensor_ != nullptr)
    this->external_power_binary_sensor_->publish_state(!present);
  if (!present) {
    this->set_battery_low_(false);
    return;
  }

  // The divider is only powered for the read
  this->battery_pending_ = true;
  this->battery_power_enable_->turn_on();
  this->set_timeout("battery", BATTERY_SETTLE_MS, [this]() {
    float adc_voltage = this->battery_adc_->sample();
    this->battery_power_enable_->turn_off();
    this->battery_pending_ = false;
    if (std::isnan(adc_voltage)) {
      ESP_LOGW(TAG, "Battery ADC read failed");
      this->check_and_update_();
      return;
    }
    float voltage = adc_voltage * this->battery_divider_;
    float level = (voltage - this->battery_empty_voltage_) /
                  (this->battery_full_voltage_ - this->battery_empty_voltage_) * 100.0f;
    this->battery_level_ = std::clamp(level, 0.0f, 100.0f);
    ESP_LOGD(TAG, "Battery %.2f V (ADC %.3f V), %.0f %%", voltage, adc_voltage, this->battery_level_);
    if (this->battery_voltage_sensor_ != nullptr)
      this->battery_voltage_sensor_->publish_state(voltage);
    if (this->battery_level_sensor_ != nullptr)
      this->battery_level_sensor_->publish_state(this->battery_level_);
    // Recovers a little above the threshold: the voltage goes up and down with load and temperature
    const float low_level = this->battery_low_level_ + (this->battery_low_ ? BATTERY_LOW_HYSTERESIS : 0.0f);
    this->set_battery_low_(this->battery_low_level_ > 0.0f && this->battery_level_ <= low_level);
    this->check_and_update_();
  });
#endif
}

void ShellyHTGen3::set_battery_low_(bool low) {
#ifdef USE_SHELLY_HT_GEN3_BATTERY
  this->battery_low_ = low;
  rtc_display_state.battery_low = low;
#ifdef USE_BINARY_SENSOR
  if (this->low_battery_binary_sensor_ != nullptr)
    this->low_battery_binary_sensor_->publish_state(low);
#endif
#endif
}

// ── Drawing ───────────────────────────────────────────────────

uint8_t ShellyHTGen3::encode_(char c) const {
  return this->font_ == SEGMENT_FONT_CLASSIC ? classic_encode(c) : seg7alpha_encode(c);
}

void ShellyHTGen3::write_digit_(const DigitMap &digit, uint8_t code) {
  this->panel_.set_segment(digit.a, (code >> 6) & 1);
  this->panel_.set_segment(digit.b, (code >> 5) & 1);
  this->panel_.set_segment(digit.c, (code >> 4) & 1);
  this->panel_.set_segment(digit.d, (code >> 3) & 1);
  this->panel_.set_segment(digit.e, (code >> 2) & 1);
  this->panel_.set_segment(digit.f, (code >> 1) & 1);
  this->panel_.set_segment(digit.g, code & 1);
}

void ShellyHTGen3::write_number_(const DigitMap &digit, int number) {
  this->write_digit_(digit, number >= 0 && number <= 9 ? SEG7_DIGITS[number] : SEG7_BLANK);
}

void ShellyHTGen3::write_text_(const DigitMap *const *digits, size_t count, const char *text) {
  bool end = text == nullptr;  // never read past the terminator
  for (size_t i = 0; i < count; i++) {
    if (!end && text[i] == '\0')
      end = true;
    this->write_digit_(*digits[i], end ? SEG7_BLANK : this->encode_(text[i]));
  }
}

void ShellyHTGen3::show_temperature(float celsius, bool fahrenheit) {
  float value = fahrenheit ? celsius * 9.0f / 5.0f + 32.0f : celsius;
  bool negative = value < 0;
  float magnitude = std::min(std::fabs(value), negative ? 99.0f : 999.0f);
  int tenths = static_cast<int>(std::lround(magnitude * 10.0f));
  // No room for the decimal from 100 on, and from -10 on because the sign takes the first digit
  bool whole = tenths >= (negative ? 100 : 1000);
  int digits = whole ? static_cast<int>(std::lround(magnitude)) : tenths;
  if (negative) {
    this->write_digit_(DIGIT_BIG_1, SEG7_MINUS);
  } else {
    this->write_digit_(DIGIT_BIG_1, digits >= 100 ? SEG7_DIGITS[digits / 100] : SEG7_BLANK);
  }
  this->write_number_(DIGIT_BIG_2, (digits / 10) % 10);
  this->write_number_(DIGIT_BIG_3, digits % 10);
  this->show_decimal_point(!whole);
  this->show_degree(true);
  this->show_unit(fahrenheit ? 'F' : 'C');
}

void ShellyHTGen3::show_unknown_temperature_() {
  this->show_text_big("--");
  this->show_degree(true);
  this->show_unit(this->temperature_unit_ == TEMPERATURE_UNIT_FAHRENHEIT ? 'F' : 'C');
}

void ShellyHTGen3::show_unknown_humidity_() {
  this->write_digit_(DIGIT_HUMIDITY_1, SEG7_MINUS);
  this->write_digit_(DIGIT_HUMIDITY_2, SEG7_MINUS);
  this->show_percent(true);
}

void ShellyHTGen3::show_humidity(int humidity) {
  humidity = std::clamp(humidity, 0, 99);
  this->write_digit_(DIGIT_HUMIDITY_1, humidity >= 10 ? SEG7_DIGITS[humidity / 10] : SEG7_BLANK);
  this->write_number_(DIGIT_HUMIDITY_2, humidity % 10);
  this->show_percent(true);
}

void ShellyHTGen3::show_time(int hours, int minutes) {
  int shown_hours = hours;
  if (this->time_format_ == TIME_FORMAT_12H) {
    bool pm = hours >= 12;
    shown_hours = hours % 12;
    if (shown_hours == 0)
      shown_hours = 12;
    if (this->am_pm_indicator_ == AM_PM_INDICATOR_ARROW)
      this->show_icon(ICON_ARROW, pm);
    if (shown_hours >= 10) {
      this->write_number_(DIGIT_CLOCK_1, shown_hours / 10);
    } else if (this->am_pm_indicator_ == AM_PM_INDICATOR_LEADING_ZERO && !pm) {
      this->write_number_(DIGIT_CLOCK_1, 0);
    } else {
      this->write_digit_(DIGIT_CLOCK_1, SEG7_BLANK);
    }
  } else {
    this->write_number_(DIGIT_CLOCK_1, shown_hours / 10);
  }
  this->write_number_(DIGIT_CLOCK_2, shown_hours % 10);
  this->write_number_(DIGIT_CLOCK_3, minutes / 10);
  this->write_number_(DIGIT_CLOCK_4, minutes % 10);
  this->show_colon(true);
}

void ShellyHTGen3::show_text_big(const char *text) {
  static constexpr const DigitMap *DIGITS[] = {&DIGIT_BIG_1, &DIGIT_BIG_2, &DIGIT_BIG_3};
  this->write_text_(DIGITS, 3, text);
}

void ShellyHTGen3::show_text_clock(const char *text) {
  static constexpr const DigitMap *DIGITS[] = {&DIGIT_CLOCK_1, &DIGIT_CLOCK_2, &DIGIT_CLOCK_3, &DIGIT_CLOCK_4};
  this->write_text_(DIGITS, 4, text);
}

void ShellyHTGen3::show_battery(uint8_t bars) {
  this->panel_.set_segment(SEGMENT_BATTERY[4], true);  // frame
  for (uint8_t i = 0; i < 4; i++)
    this->panel_.set_segment(SEGMENT_BATTERY[i], bars > i);
}

void ShellyHTGen3::show_signal(uint8_t bars) {
  for (uint8_t i = 0; i < 4; i++)
    this->panel_.set_segment(SEGMENT_SIGNAL[i], bars > i);
}

void ShellyHTGen3::request_full_refresh() {
  this->panel_.request_full_refresh();
  this->shown_temperature_ = -1000;
}

bool ShellyHTGen3::icon_state_(Icon icon, bool fallback) const {
#ifdef USE_BINARY_SENSOR
  auto *sensor = this->icon_sensors_[icon];
  if (sensor != nullptr && sensor->has_state())
    return sensor->state;
#endif
  return fallback;
}

bool ShellyHTGen3::get_system_time(int &hour, int &minute) {
  // The system clock keeps running in deep sleep: after one SNTP sync it is valid on every wake
  struct timeval tv{};
  gettimeofday(&tv, nullptr);
  if (tv.tv_sec < CLOCK_VALID_AFTER)
    return false;
  struct tm tm{};
  localtime_r(&tv.tv_sec, &tm);
  hour = tm.tm_hour;
  minute = tm.tm_min;
  return true;
}

// ── Display state ─────────────────────────────────────────────

bool ShellyHTGen3::get_readings_(int &temperature, int &humidity) const {
  // A sensor without a state has not been read since boot; one that is unknown (NaN) is shown as dashes
  if (this->temperature_sensor_->has_state() && this->humidity_sensor_->has_state()) {
    const float t = this->temperature_sensor_->state;
    const float h = this->humidity_sensor_->state;
    temperature = std::isnan(t) ? READING_UNKNOWN : static_cast<int>(std::lround(t * 10.0f));
    humidity = std::isnan(h) ? READING_UNKNOWN : static_cast<int>(std::lround(h));
    return true;
  }
  if (!this->reading_timed_out_)
    return false;
  if (this->wifi_skipped_ && rtc_state_valid()) {
    // Wake without Wi-Fi: on_ready, which ends the wake, only comes after a redraw, so draw the last reading
    temperature = rtc_display_state.temperature;
    humidity = rtc_display_state.humidity;
  } else {
    temperature = READING_UNKNOWN;
    humidity = READING_UNKNOWN;
  }
  return true;
}

bool ShellyHTGen3::reading_changed(int value, int shown, int min_change) {
  if (value == READING_UNKNOWN || shown == READING_UNKNOWN)
    return value != shown;
  return std::abs(value - shown) >= min_change;
}

void ShellyHTGen3::check_and_update_() {
  if (this->ota_active_)
    return;
#ifdef USE_SHELLY_HT_GEN3_BATTERY
  // Drawing waits for the first battery read; read_battery_() calls this again once it has the level
  if (this->battery_pending_ || !this->battery_read_once_)
    return;
#endif

  int temperature;
  int humidity;
  if (!this->get_readings_(temperature, humidity))
    return;

  int hour = -1;
  int minute = -1;
  get_system_time(hour, minute);

  int signal_bars = 0;
  bool wifi_connected = false;
  if (!this->wifi_skipped_) {
    if (this->wifi_signal_sensor_ != nullptr && this->wifi_signal_sensor_->has_state()) {
      float rssi = this->wifi_signal_sensor_->state;
      if (rssi > -50) {
        signal_bars = 4;
      } else if (rssi > -65) {
        signal_bars = 3;
      } else if (rssi > -75) {
        signal_bars = 2;
      } else if (rssi > -85) {
        signal_bars = 1;
      }
    }
#ifdef USE_WIFI
    wifi_connected = wifi::global_wifi_component != nullptr && wifi::global_wifi_component->is_connected();
#endif
  }

  int battery_bars = -1;
  if (!std::isnan(this->battery_level_)) {
    // Bars from above 0 / 25 / 50 / 75 %
    battery_bars = this->battery_level_ <= 0 ? 0 : std::min(4, static_cast<int>(this->battery_level_ / 25.0f) + 1);
  }

  uint8_t icons = 0;
  const bool fallbacks[ICON_COUNT] = {temperature != READING_UNKNOWN && temperature < FROST_TEMPERATURE * 10,
                                      false,
                                      false,
                                      false,
                                      wifi_connected,
                                      false,
                                      false};
  for (uint8_t i = 0; i < ICON_COUNT; i++) {
    if (this->icon_state_(static_cast<Icon>(i), fallbacks[i]))
      icons |= 1 << i;
  }

  if (!reading_changed(temperature, this->shown_temperature_, this->temperature_min_change_) &&
      !reading_changed(humidity, this->shown_humidity_, this->humidity_min_change_) && hour == this->shown_hour_ &&
      minute == this->shown_minute_ && signal_bars == this->shown_signal_bars_ &&
      battery_bars == this->shown_battery_bars_ && this->battery_low_ == this->shown_battery_low_ &&
      icons == this->shown_icons_)
    return;

  ESP_LOGD(TAG, "Drawing %.1f °C, %.0f %%, %02d:%02d, signal %d, battery %d%s%s",
           temperature == READING_UNKNOWN ? NAN : temperature / 10.0f,
           humidity == READING_UNKNOWN ? NAN : static_cast<float>(humidity), hour, minute, signal_bars, battery_bars,
           this->battery_low_ ? " (low)" : "", this->wifi_skipped_ ? " (no Wi-Fi)" : "");
  this->shown_temperature_ = temperature;
  this->shown_humidity_ = humidity;
  this->shown_hour_ = hour;
  this->shown_minute_ = minute;
  this->shown_signal_bars_ = signal_bars;
  this->shown_battery_bars_ = battery_bars;
  this->shown_battery_low_ = this->battery_low_;
  this->shown_icons_ = icons;

  rtc_display_state.temperature = static_cast<int16_t>(temperature);
  rtc_display_state.humidity = static_cast<int16_t>(humidity);
  if (!rtc_state_valid()) {
    rtc_display_state.wake_count = 0;
    rtc_display_state.magic = DISPLAY_RTC_MAGIC;
  }

  this->panel_.clear();
  if (temperature == READING_UNKNOWN) {
    this->show_unknown_temperature_();
  } else {
    this->show_temperature(temperature / 10.0f, this->temperature_unit_ == TEMPERATURE_UNIT_FAHRENHEIT);
  }
  if (humidity == READING_UNKNOWN) {
    this->show_unknown_humidity_();
  } else {
    this->show_humidity(humidity);
  }
  if (this->battery_low_) {
    // In place of the clock: the battery icon alone is easy to miss
    this->show_text_clock(" Lo ");
  } else if (hour >= 0) {
    this->show_time(hour, minute);
  }
  this->show_signal(signal_bars);
  for (uint8_t i = 0; i < ICON_COUNT; i++) {
    // The 12 h clock owns the arrow when it marks PM
    if (i == ICON_ARROW && hour >= 0 && this->time_format_ == TIME_FORMAT_12H &&
        this->am_pm_indicator_ == AM_PM_INDICATOR_ARROW)
      continue;
    this->show_icon(static_cast<Icon>(i), icons & (1 << i));
  }
  if (battery_bars >= 0)
    this->show_battery(this->battery_low_ ? 0 : battery_bars);

  this->update_callback_.call();
  this->commit_();

  if (this->wifi_skipped_) {
    // Wake without Wi-Fi: done once the panel is drawn
    this->ready_pending_ = true;
    this->enable_loop();
  }
}

void ShellyHTGen3::commit_() {
  if (!this->panel_.is_idle()) {
    this->commit_pending_ = true;
    return;
  }
  if (this->panel_.commit(App.get_loop_component_start_time()))
    this->enable_loop();
}

void ShellyHTGen3::commit_blocking_() {
  this->panel_.finish();
  this->commit_pending_ = false;
  this->panel_.commit(millis());
  this->panel_.finish();
  if (this->panel_.take_error())
    this->status_set_warning(LOG_STR("Display refresh failed"));
}

// ── OTA screens ───────────────────────────────────────────────

#ifdef USE_OTA_STATE_LISTENER
void ShellyHTGen3::on_ota_global_state(ota::OTAState state, float progress, uint8_t error,
                                       ota::OTAComponent *component) {
  switch (state) {
    case ota::OTA_STARTED:
      this->ota_active_ = true;
      this->panel_.clear();
      this->show_text_clock(" ESP");
      this->show_text_big("otA");
      this->write_digit_(DIGIT_HUMIDITY_2, SEG7_DOT);
      break;
    case ota::OTA_IN_PROGRESS: {
      if (!this->ota_active_)
        return;
      uint8_t code = SEG7_BLANK;
      if (progress >= 80.0f) {
        code = SEG7_COLON;
      } else if (progress >= 60.0f) {
        code = SEG7_EQUAL;
      } else if (progress >= 40.0f) {
        code = SEG7_MINUS;
      } else if (progress >= 20.0f) {
        code = SEG7_DOT;
      }
      this->write_digit_(DIGIT_HUMIDITY_2, code);
      break;
    }
    case ota::OTA_COMPLETED:
      this->panel_.clear();
      this->show_text_clock("donE");
      this->show_text_big("Cya");
      break;
    case ota::OTA_ABORT:
    case ota::OTA_ERROR:
      this->panel_.clear();
      this->show_text_clock("Err ");
      this->show_text_big("otA");
      this->commit_blocking_();
      this->ota_active_ = false;
      // Back to the readings on the next update
      this->shown_temperature_ = -1000;
      return;
  }
  // The OTA blocks the main loop, so the panel is driven here
  this->commit_blocking_();
}
#endif

// ── Lifecycle ─────────────────────────────────────────────────

#ifdef USE_DEEP_SLEEP
/// Woken by the button. IDF 6 reports every wakeup source, and deep_sleep's single cause puts the
/// timer first, so a press that coincides with the timer would count as a timer wake.
static bool woke_from_button() {
#if defined(USE_ESP32) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
  static constexpr uint32_t BUTTON_CAUSES =
      BIT(ESP_SLEEP_WAKEUP_GPIO) | BIT(ESP_SLEEP_WAKEUP_EXT0) | BIT(ESP_SLEEP_WAKEUP_EXT1);
  return (esp_sleep_get_wakeup_causes() & BUTTON_CAUSES) != 0;
#else
  return deep_sleep::get_wakeup_cause() == deep_sleep::WAKEUP_CAUSE_GPIO;
#endif
}
#endif

void ShellyHTGen3::decide_wifi_() {
#ifdef USE_DEEP_SLEEP
  this->deep_sleep_mode_ = true;
#ifdef USE_SHELLY_HT_GEN3_BATTERY
  // On USB without batteries: always on
  if (this->battery_presence_->has_state() && !this->battery_presence_->state) {
    this->deep_sleep_mode_ = false;
    ESP_LOGI(TAG, "No batteries: always on");
  }
#endif
  if (!this->deep_sleep_mode_ || this->wifi_update_every_ == 0)
    return;

  int hour;
  int minute;
  if (!get_system_time(hour, minute) || !rtc_state_valid()) {
    // Power-up: Wi-Fi is needed for the clock and a first reading
    rtc_display_state.wake_count = 0;
    ESP_LOGI(TAG, "First wake: Wi-Fi on");
    return;
  }
  // A button press always connects (to reach Home Assistant or for OTA)
  bool button_wake = woke_from_button();
  rtc_display_state.wake_count++;
  bool wifi_wake = button_wake || rtc_display_state.wake_count % this->wifi_update_every_ == 0;
  ESP_LOGI(TAG, "Wake %" PRIu32 " of %" PRIu32 ": Wi-Fi %s%s", rtc_display_state.wake_count, this->wifi_update_every_,
           wifi_wake ? "on" : "off", button_wake ? " (button)" : "");
#ifdef USE_WIFI
  // Runs before WiFiComponent::setup() (higher priority), which starts Wi-Fi unless enable_on_boot
  // is off; disable() here would be undone by that start
  if (!wifi_wake && wifi::global_wifi_component != nullptr) {
    wifi::global_wifi_component->set_enable_on_boot(false);
    this->wifi_skipped_ = true;
  }
#endif
#endif
}

void ShellyHTGen3::setup() {
  this->decide_wifi_();
  this->panel_.setup(millis());
#ifdef USE_SHELLY_HT_GEN3_BATTERY
  // Keeps the hysteresis across deep sleep
  if (rtc_state_valid() && this->battery_low_level_ > 0.0f)
    this->battery_low_ = rtc_display_state.battery_low;
#endif

  // The first drawing waits for a reading, but not forever: a wake without Wi-Fi ends after it
  auto draw_first_reading = [this](float) {
    if (this->shown_temperature_ == -1000)
      this->check_and_update_();
  };
  this->temperature_sensor_->add_on_state_callback(draw_first_reading);
  this->humidity_sensor_->add_on_state_callback(draw_first_reading);
  this->set_timeout("reading", this->wifi_skipped_ ? this->reading_timeout_ : FIRST_READING_TIMEOUT_MS, [this]() {
    this->reading_timed_out_ = true;
    if (!this->temperature_sensor_->has_state() || !this->humidity_sensor_->has_state())
      ESP_LOGW(TAG, "No reading from the temperature and humidity sensors");
    this->check_and_update_();
  });

#ifdef USE_TIME
  if (this->time_ != nullptr) {
    // First boot: SNTP syncs after Wi-Fi connects; draw the clock before the wake ends
    this->time_->add_on_time_sync_callback([this]() {
      this->shown_hour_ = -2;
      this->check_and_update_();
    });
  }
#endif
#ifdef USE_OTA_STATE_LISTENER
  ota::get_global_ota_callback()->add_global_state_listener(this);
#endif
}

void ShellyHTGen3::loop() {
  uint32_t now = App.get_loop_component_start_time();
  if (!this->panel_.step(now))
    return;
  this->status_comm_result(!this->panel_.take_error(), LOG_STR("Display refresh failed"));
  if (this->commit_pending_) {
    this->commit_pending_ = false;
    if (this->panel_.commit(now))
      return;
  }
  if (this->ready_pending_) {
    this->ready_pending_ = false;
    this->ready_callback_.call();
  }
  this->disable_loop();
}

void ShellyHTGen3::update() {
#ifdef USE_SHELLY_HT_GEN3_BATTERY
  uint32_t now = millis();
  if (!this->battery_read_once_ || now - this->battery_last_read_ms_ >= this->battery_update_interval_) {
    this->battery_read_once_ = true;
    this->battery_last_read_ms_ = now;
    this->read_battery_();
  }
#endif
  this->check_and_update_();
}

bool ShellyHTGen3::teardown() {
  // Finish the drawing, then power the panel off, so the next wake can draw a partial refresh
  uint32_t now = millis();
  if (!this->panel_.step(now))
    return false;
  if (this->commit_pending_) {
    this->commit_pending_ = false;
    if (this->panel_.commit(now))
      return false;
  }
  if (!this->panel_.is_powered_off()) {
    this->panel_.start_power_off();
    return false;
  }
  return true;
}

void ShellyHTGen3::on_powerdown() {
  if (!this->panel_.is_idle() || !this->panel_.is_powered_off())
    this->panel_.cut_power();
}

void ShellyHTGen3::dump_config() {
  static constexpr const char *FONTS[] = {"seg7alpha", "classic"};
  ESP_LOGCONFIG(TAG,
                "Shelly H&T Gen3:\n"
                "  Mode: %s\n"
                "  Font: %s\n"
                "  Temperature unit: %s\n"
                "  Time format: %s",
                this->deep_sleep_mode_ ? "deep sleep" : "always on", FONTS[this->font_],
                this->temperature_unit_ == TEMPERATURE_UNIT_FAHRENHEIT ? "°F" : "°C",
                this->time_format_ == TIME_FORMAT_12H ? "12 h" : "24 h");
  if (this->deep_sleep_mode_)
    ESP_LOGCONFIG(TAG, "  Wi-Fi every %" PRIu32 " wakes (0 = every wake)", this->wifi_update_every_);
  LOG_I2C_DEVICE(this);
  LOG_UPDATE_INTERVAL(this);
  LOG_PIN("  Reset pin: ", this->panel_.get_reset_pin());
  LOG_PIN("  Busy pin: ", this->panel_.get_busy_pin());
  LOG_PIN("  Enable pin: ", this->panel_.get_enable_pin());
#ifdef USE_SHELLY_HT_GEN3_BATTERY
  ESP_LOGCONFIG(TAG,
                "  Battery:\n"
                "    Divider: %.3f\n"
                "    Range: %.2f-%.2f V\n"
                "    Low at: %.0f %%\n"
                "    Present: %s",
                this->battery_divider_, this->battery_empty_voltage_, this->battery_full_voltage_,
                this->battery_low_level_, YESNO(this->is_battery_present()));
#endif
  LOG_SENSOR("  ", "Battery voltage", this->battery_voltage_sensor_);
  LOG_SENSOR("  ", "Battery level", this->battery_level_sensor_);
#ifdef USE_BINARY_SENSOR
  LOG_BINARY_SENSOR("  ", "External power", this->external_power_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Low battery", this->low_battery_binary_sensor_);
#endif
}

}  // namespace esphome::shelly_ht_gen3

#include "uc8119.h"

#include "esphome/core/application.h"
#include "esphome/core/log.h"

#include <cstring>

#ifdef USE_ESP32
#include <esp_attr.h>
#endif

namespace esphome::shelly_ht_gen3 {

ESPHOME_LOG_TAG(TAG, "shelly_ht_gen3.uc8119");

// Captured from the Shelly H&T Gen3 stock firmware
static constexpr uint8_t PSR_VALUE[] = {0x0F};
static constexpr uint8_t PWR_VALUE[] = {0x46, 0x46};
static constexpr uint8_t PLL_VALUE[] = {0x07};
static constexpr uint8_t PFS_CLEAR[] = {0x00};
static constexpr uint8_t PFS_NORMAL[] = {0x06};
static constexpr uint8_t POF_VALUE[] = {0x03};
static constexpr uint8_t VCOM_VALUE[] = {0x00, 0x87, 0x00};

static constexpr uint8_t LUT_CLEAR_VCOM[LUT_SIZE] = {0x5E, 0xBC, 0x01, 0x9E, 0x7C, 0x01, 0x00, 0x00,
                                                     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static constexpr uint8_t LUT_CLEAR_WB[LUT_SIZE] = {0x9E, 0xBC, 0x01, 0x5E, 0x7C, 0x01, 0x00, 0x00,
                                                   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static constexpr uint8_t LUT_CLEAR_BD[LUT_SIZE] = {0x9E, 0x7C, 0x01, 0x5E, 0xBC, 0x01, 0x00, 0x00,
                                                   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static constexpr uint8_t LUT_NORMAL_VCOM[LUT_SIZE] = {0x68, 0xA8, 0x01, 0x81, 0x00, 0x01, 0x41, 0x00,
                                                      0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static constexpr uint8_t LUT_NORMAL_WB[LUT_SIZE] = {0x68, 0xA8, 0x01, 0x41, 0x00, 0x01, 0x41, 0x00,
                                                    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static constexpr uint8_t LUT_NORMAL_BB[LUT_SIZE] = {0xA8, 0xA8, 0x01, 0x81, 0x00, 0x01, 0x41, 0x00,
                                                    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static constexpr uint8_t LUT_NORMAL_3[LUT_SIZE] = {0x68, 0x68, 0x01, 0x81, 0x00, 0x01, 0x41, 0x00,
                                                   0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static constexpr uint8_t LUT_NORMAL_BD[LUT_SIZE] = {0x68, 0xA8, 0x01, 0x81, 0x00, 0x01, 0x81, 0x00,
                                                    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

/// Panel content kept across deep sleep (RTC memory survives deep sleep, not a power cycle)
struct PanelRtcState {
  uint32_t magic;
  uint32_t update_count;
  uint8_t framebuffer[FB_DATA_SIZE];
};
/// Changes with the layout, so a firmware update with another layout starts clean
static constexpr uint32_t PANEL_RTC_MAGIC = 0x81190000 | sizeof(PanelRtcState);

#ifdef USE_ESP32
static RTC_DATA_ATTR PanelRtcState rtc_panel_state;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
#endif

void UC8119::save_to_rtc_() const {
#ifdef USE_ESP32
  if (this->full_refresh_requested_) {
    // Panel content unknown: the next wake starts with a full refresh
    rtc_panel_state.magic = 0;
    return;
  }
  std::memcpy(rtc_panel_state.framebuffer, this->committed_fb_, FB_DATA_SIZE);
  rtc_panel_state.update_count = this->update_count_;
  rtc_panel_state.magic = PANEL_RTC_MAGIC;
#endif
}

bool UC8119::load_from_rtc_() {
#ifdef USE_ESP32
  if (rtc_panel_state.magic != PANEL_RTC_MAGIC)
    return false;
  std::memcpy(this->committed_fb_, rtc_panel_state.framebuffer, FB_DATA_SIZE);
  this->update_count_ = rtc_panel_state.update_count;
  return true;
#else
  return false;
#endif
}

void UC8119::setup(uint32_t now) {
  // Panel unpowered and out of reset until the power-on steps run
  setup_output_pin(this->enable_pin_, false);
  setup_output_pin(this->reset_pin_, true);
  this->busy_pin_->setup();

  std::memset(this->tx_blank_fb_, 0xFF, FB_DATA_SIZE);
  this->tx_blank_fb_[FB_DATA_SIZE] = FB_TERMINATOR;
  this->tx_fb_[FB_DATA_SIZE] = FB_TERMINATOR;
  this->tx_old_fb_[FB_DATA_SIZE] = FB_TERMINATOR;
  this->clear();

  if (this->load_from_rtc_()) {
    // Wake from deep sleep: the panel still shows committed_fb_
    this->has_old_fb_ = true;
    ESP_LOGD(TAG, "Panel content restored from RTC memory (%" PRIu32 " updates)", this->update_count_);
  } else {
    // Power-up: content unknown, so the first refresh is a full one
    std::memset(this->committed_fb_, 0xFF, FB_DATA_SIZE);
    this->full_refresh_requested_ = true;
  }
  this->last_full_refresh_ms_ = now;

  this->begin_ops_();
  this->add_power_on_();
}

void UC8119::begin_ops_() {
  this->op_count_ = 0;
  this->op_index_ = 0;
  this->op_started_ = false;
}

void UC8119::add_op_(PanelOpCode code, uint8_t reg, const uint8_t *data, uint8_t len) {
  if (this->op_count_ >= MAX_PANEL_OPS) {
    ESP_LOGE(TAG, "Step list full");
    return;
  }
  this->ops_[this->op_count_++] = PanelOp{code, reg, data, len};
}

void UC8119::add_power_on_() {
  this->add_op_(PanelOpCode::ENABLE, 0, nullptr, 1);
  this->add_op_(PanelOpCode::DELAY, 0, nullptr, 5);
  this->add_op_(PanelOpCode::RESET, 0, nullptr, 0);
  this->add_op_(PanelOpCode::DELAY, 0, nullptr, 10);
  this->add_op_(PanelOpCode::RESET, 0, nullptr, 1);
  this->add_op_(PanelOpCode::DELAY, 0, nullptr, 1);
  this->add_op_(PanelOpCode::WAIT_BUSY);
  this->powered_off_ = false;
}

void UC8119::add_config_preamble_() {
  this->add_command_(UC8119_REG_PON, nullptr, 0);
  this->add_op_(PanelOpCode::WAIT_BUSY);
  this->add_command_(UC8119_REG_PSR, PSR_VALUE, sizeof(PSR_VALUE));
  this->add_command_(UC8119_REG_PWR, PWR_VALUE, sizeof(PWR_VALUE));
  this->add_command_(UC8119_REG_PLL, PLL_VALUE, sizeof(PLL_VALUE));
}

void UC8119::add_normal_mode_() {
  this->add_config_preamble_();
  this->add_command_(UC8119_REG_PFS, PFS_NORMAL, sizeof(PFS_NORMAL));
  this->add_command_(UC8119_REG_VCOM, VCOM_VALUE, sizeof(VCOM_VALUE));
  this->add_command_(UC8119_REG_LUTC, LUT_NORMAL_VCOM, LUT_SIZE);
  this->add_command_(UC8119_REG_LUTWB, LUT_NORMAL_WB, LUT_SIZE);
  this->add_command_(UC8119_REG_LUTBB, LUT_NORMAL_BB, LUT_SIZE);
  this->add_command_(UC8119_REG_LUT3, LUT_NORMAL_3, LUT_SIZE);
  this->add_command_(UC8119_REG_LUTBD, LUT_NORMAL_BD, LUT_SIZE);
}

void UC8119::add_refresh_() {
  this->add_command_(UC8119_REG_DRF, nullptr, 0);
  this->add_op_(PanelOpCode::WAIT_BUSY);
}

void UC8119::add_power_off_cmd_() {
  this->add_command_(UC8119_REG_POF, POF_VALUE, sizeof(POF_VALUE));
  this->add_op_(PanelOpCode::WAIT_BUSY);
}

void UC8119::queue_full_refresh_() {
  ESP_LOGD(TAG, "Full refresh");
  // Clear pass
  this->add_config_preamble_();
  this->add_command_(UC8119_REG_PFS, PFS_CLEAR, sizeof(PFS_CLEAR));
  this->add_command_(UC8119_REG_LUTC, LUT_CLEAR_VCOM, LUT_SIZE);
  this->add_command_(UC8119_REG_LUTWB, LUT_CLEAR_WB, LUT_SIZE);
  this->add_command_(UC8119_REG_LUTBD, LUT_CLEAR_BD, LUT_SIZE);
  this->add_command_(UC8119_REG_FB, this->tx_blank_fb_, sizeof(this->tx_blank_fb_));
  this->add_refresh_();
  this->add_power_off_cmd_();
  // White pass
  this->add_normal_mode_();
  this->add_command_(UC8119_REG_FB, this->tx_blank_fb_, sizeof(this->tx_blank_fb_));
  this->add_refresh_();
  // Content, unless the display is blank
  if (std::memcmp(this->tx_fb_, this->tx_blank_fb_, FB_DATA_SIZE) != 0) {
    this->add_command_(UC8119_REG_FB, this->tx_fb_, sizeof(this->tx_fb_));
    this->add_refresh_();
  }
  this->add_power_off_cmd_();
}

void UC8119::queue_partial_refresh_(bool with_old_fb) {
  ESP_LOGV(TAG, "Partial refresh%s", with_old_fb ? " (old framebuffer from RTC memory)" : "");
  this->add_normal_mode_();
  if (with_old_fb) {
    // Tells the controller what the panel shows after deep sleep
    this->add_command_(UC8119_REG_OLDFB, this->tx_old_fb_, sizeof(this->tx_old_fb_));
  }
  this->add_command_(UC8119_REG_FB, this->tx_fb_, sizeof(this->tx_fb_));
  this->add_refresh_();
  this->add_power_off_cmd_();
}

void UC8119::set_segment(uint8_t index, bool on) {
  if (index >= FB_SEGMENTS)
    return;
  uint8_t mask = 1 << (7 - (index % 8));
  if (on) {
    this->framebuffer_[index / 8] &= ~mask;
  } else {
    this->framebuffer_[index / 8] |= mask;
  }
}

void UC8119::clear() { std::memset(this->framebuffer_, 0xFF, FB_DATA_SIZE); }

bool UC8119::is_dirty() const { return std::memcmp(this->framebuffer_, this->committed_fb_, FB_DATA_SIZE) != 0; }

bool UC8119::commit(uint32_t now) {
  if (!this->is_dirty() && !this->full_refresh_requested_)
    return false;

  this->update_count_++;
  // Time-based for always-on (millis() restarts every wake), count-based for deep sleep
  bool full =
      this->full_refresh_requested_ ||
      (this->ghost_clear_interval_ms_ > 0 && now - this->last_full_refresh_ms_ >= this->ghost_clear_interval_ms_) ||
      (this->full_update_every_ > 0 && this->update_count_ % this->full_update_every_ == 0);

  std::memcpy(this->tx_fb_, this->framebuffer_, FB_DATA_SIZE);
  this->begin_ops_();
  if (this->powered_off_)
    this->add_power_on_();
  if (full) {
    this->queue_full_refresh_();
    this->full_refresh_requested_ = false;
    this->last_full_refresh_ms_ = now;
  } else {
    std::memcpy(this->tx_old_fb_, this->committed_fb_, FB_DATA_SIZE);
    this->queue_partial_refresh_(this->has_old_fb_);
  }
  this->has_old_fb_ = false;
  std::memcpy(this->committed_fb_, this->framebuffer_, FB_DATA_SIZE);
  this->refreshing_ = true;
  return true;
}

void UC8119::start_power_off() {
  this->save_to_rtc_();
  this->begin_ops_();
  this->add_power_off_cmd_();
  this->add_op_(PanelOpCode::ENABLE, 0, nullptr, 0);
  this->powered_off_ = true;
}

void UC8119::cut_power() {
  if (this->refreshing_)
    this->full_refresh_requested_ = true;
  this->save_to_rtc_();
  if (this->enable_pin_ != nullptr)
    this->enable_pin_->digital_write(false);
  this->op_index_ = this->op_count_;
  this->refreshing_ = false;
  this->powered_off_ = true;
}

bool UC8119::run_op_(const PanelOp &op, uint32_t now) {
  if (!this->op_started_) {
    this->op_started_ = true;
    this->op_start_ms_ = now;
  }
  switch (op.code) {
    case PanelOpCode::COMMAND: {
      i2c::ErrorCode err =
          op.len == 0 ? this->device_->write(&op.reg, 1) : this->device_->write_register(op.reg, op.data, op.len);
      if (err != i2c::ERROR_OK) {
        ESP_LOGW(TAG, "Writing register 0x%02X failed (%d)", op.reg, err);
        this->error_ = true;
        // Panel state unknown: drop the rest and redraw everything next time
        this->op_index_ = this->op_count_;
        this->full_refresh_requested_ = true;
        if (this->powered_off_ && this->enable_pin_ != nullptr)
          this->enable_pin_->digital_write(false);
      }
      return true;
    }
    case PanelOpCode::WAIT_BUSY:
      if (this->busy_pin_->digital_read())
        return true;
      if (now - this->op_start_ms_ < BUSY_TIMEOUT_MS)
        return false;
      ESP_LOGW(TAG, "Panel stayed busy for %" PRIu32 " ms", BUSY_TIMEOUT_MS);
      this->error_ = true;
      this->full_refresh_requested_ = true;
      return true;
    case PanelOpCode::DELAY:
      return now - this->op_start_ms_ >= op.len;
    case PanelOpCode::ENABLE:
      if (this->enable_pin_ != nullptr)
        this->enable_pin_->digital_write(op.len != 0);
      return true;
    case PanelOpCode::RESET:
      this->reset_pin_->digital_write(op.len != 0);
      return true;
  }
  return true;
}

bool UC8119::step(uint32_t now) {
  while (this->op_index_ < this->op_count_) {
    if (!this->run_op_(this->ops_[this->op_index_], now))
      return false;
    if (this->op_index_ < this->op_count_)
      this->op_index_++;
    this->op_started_ = false;
  }
  this->refreshing_ = false;
  return true;
}

void UC8119::finish() {
  while (!this->step(millis())) {
    delay(1);
    App.feed_wdt();
  }
}

}  // namespace esphome::shelly_ht_gen3

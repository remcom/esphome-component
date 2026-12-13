#pragma once

// Reworked from oxynatOr/esphome-shelly_ht_gen3 and oxynatOr/esphome-uc8119 (MIT License,
// Copyright (c) 2026 oxynatOr); not a copy: see docs/shelly_ht_gen3.md for the changes
// and the license text.

#include "esphome/components/i2c/i2c.h"
#include "esphome/core/gpio.h"
#include "esphome/core/hal.h"

#include <array>
#include <cstdint>

namespace esphome::shelly_ht_gen3 {

// UltraChip UC8119 segment e-paper controller (I2C). Commands and LUTs are captured from
// the Shelly H&T Gen3 stock firmware (oxynatOr/esphome-uc8119).
static constexpr uint8_t UC8119_REG_PSR = 0x00;    ///< Panel setting
static constexpr uint8_t UC8119_REG_PWR = 0x01;    ///< Power setting
static constexpr uint8_t UC8119_REG_POF = 0x02;    ///< Power off
static constexpr uint8_t UC8119_REG_PFS = 0x03;    ///< Mode: 0x00 clear, 0x06 normal
static constexpr uint8_t UC8119_REG_PON = 0x04;    ///< Power on
static constexpr uint8_t UC8119_REG_DRF = 0x12;    ///< Display refresh
static constexpr uint8_t UC8119_REG_VCOM = 0x15;   ///< VCOM / timing
static constexpr uint8_t UC8119_REG_FB = 0x18;     ///< New framebuffer
static constexpr uint8_t UC8119_REG_OLDFB = 0x1C;  ///< Framebuffer on the panel (for a differential refresh)
static constexpr uint8_t UC8119_REG_LUTC = 0x20;   ///< LUT VCOM
static constexpr uint8_t UC8119_REG_LUTWB = 0x23;  ///< LUT white to black
static constexpr uint8_t UC8119_REG_LUTBB = 0x24;  ///< LUT black to black
static constexpr uint8_t UC8119_REG_LUT3 = 0x25;   ///< LUT extra
static constexpr uint8_t UC8119_REG_LUTBD = 0x26;  ///< LUT border
static constexpr uint8_t UC8119_REG_PLL = 0x30;    ///< PLL control

/// Framebuffer bytes (136 segments); a bit is 0 for a black segment
static constexpr uint8_t FB_DATA_SIZE = 17;
static constexpr uint8_t FB_SEGMENTS = FB_DATA_SIZE * 8;
/// The controller expects 0x80 after the framebuffer
static constexpr uint8_t FB_TERMINATOR = 0x80;
static constexpr uint8_t LUT_SIZE = 15;
/// Longest wait for the panel to drop BUSY before the step is given up
static constexpr uint32_t BUSY_TIMEOUT_MS = 5000;
/// Room for power-on plus a full refresh
static constexpr size_t MAX_PANEL_OPS = 48;

enum class PanelOpCode : uint8_t {
  COMMAND,    ///< Write register `reg` with `len` bytes of `data`
  WAIT_BUSY,  ///< Wait until the BUSY pin is high (idle)
  DELAY,      ///< Wait `len` ms
  ENABLE,     ///< Set the panel power gate to `len`
  RESET,      ///< Set the reset pin to `len`
};

struct PanelOp {
  PanelOpCode code;
  uint8_t reg;
  const uint8_t *data;
  uint8_t len;
};

/**
 * @brief UC8119 driver. Refreshes run as a list of steps advanced by step(), so the main loop
 * is never blocked while the panel is busy (a full refresh takes seconds).
 *
 * Owned by ShellyHTGen3, which is the I2C device and the Component; this class is not one.
 */
class UC8119 {
 public:
  UC8119(i2c::I2CDevice *device, GPIOPin *reset_pin, GPIOPin *busy_pin)
      : device_(device), reset_pin_(reset_pin), busy_pin_(busy_pin) {}

  void set_enable_pin(GPIOPin *pin) { this->enable_pin_ = pin; }
  GPIOPin *get_reset_pin() const { return this->reset_pin_; }
  GPIOPin *get_busy_pin() const { return this->busy_pin_; }
  GPIOPin *get_enable_pin() const { return this->enable_pin_; }
  void set_full_update_every(uint32_t count) { this->full_update_every_ = count; }
  void set_ghost_clear_interval(uint32_t ms) { this->ghost_clear_interval_ms_ = ms; }

  /// Sets up the pins and starts powering the panel on
  void setup(uint32_t now);
  /// Runs the queued steps until one has to wait. Returns true when nothing is queued.
  bool step(uint32_t now);
  /// Runs the queued steps to the end, blocking
  void finish();
  bool is_idle() const { return this->op_index_ >= this->op_count_; }
  /// Set when a step failed (I2C error or BUSY timeout); reading clears it
  bool take_error() {
    bool error = this->error_;
    this->error_ = false;
    return error;
  }

  void set_segment(uint8_t index, bool on);
  void clear();
  bool is_dirty() const;
  /// Full (ghost-clearing) refresh on the next commit
  void request_full_refresh() { this->full_refresh_requested_ = true; }
  /// Queues a refresh when the framebuffer differs from the panel (or a full refresh is due).
  /// Returns false when nothing needs to be drawn. Call only when is_idle().
  bool commit(uint32_t now);

  /// Queues power-off; the framebuffer is kept in RTC memory so the next wake can draw a
  /// differential refresh. Call only when is_idle().
  void start_power_off();
  bool is_powered_off() const { return this->powered_off_; }
  /// Last resort when power-off did not finish: cut the panel power. An interrupted refresh
  /// leaves the panel content unknown, so the next wake does a full refresh.
  void cut_power();

 protected:
  void begin_ops_();
  void add_op_(PanelOpCode code, uint8_t reg = 0, const uint8_t *data = nullptr, uint8_t len = 0);
  void add_command_(uint8_t reg, const uint8_t *data, uint8_t len) {
    this->add_op_(PanelOpCode::COMMAND, reg, data, len);
  }
  void add_power_on_();
  void add_config_preamble_();
  void add_normal_mode_();
  void add_refresh_();
  void add_power_off_cmd_();
  void queue_full_refresh_();
  void queue_partial_refresh_(bool with_old_fb);
  bool run_op_(const PanelOp &op, uint32_t now);
  void save_to_rtc_() const;
  bool load_from_rtc_();

  i2c::I2CDevice *device_;
  GPIOPin *reset_pin_;
  GPIOPin *busy_pin_;
  GPIOPin *enable_pin_{nullptr};
  uint32_t full_update_every_{10};
  uint32_t ghost_clear_interval_ms_{30 * 60 * 1000};

  std::array<PanelOp, MAX_PANEL_OPS> ops_{};
  size_t op_count_{0};
  size_t op_index_{0};
  /// Start of the current op (DELAY / WAIT_BUSY)
  uint32_t op_start_ms_{0};
  bool op_started_{false};
  bool error_{false};

  uint8_t framebuffer_[FB_DATA_SIZE]{};
  /// What the panel shows once the queued refresh is done
  uint8_t committed_fb_[FB_DATA_SIZE]{};
  /// Framebuffers as sent (with terminator); stable while the steps run
  uint8_t tx_fb_[FB_DATA_SIZE + 1]{};
  uint8_t tx_old_fb_[FB_DATA_SIZE + 1]{};
  uint8_t tx_blank_fb_[FB_DATA_SIZE + 1]{};

  uint32_t update_count_{0};
  uint32_t last_full_refresh_ms_{0};
  bool full_refresh_requested_{false};
  /// committed_fb_ came from RTC memory: the first refresh sends it as the old framebuffer
  bool has_old_fb_{false};
  bool powered_off_{false};
  /// A refresh is queued or running
  bool refreshing_{false};
};

}  // namespace esphome::shelly_ht_gen3

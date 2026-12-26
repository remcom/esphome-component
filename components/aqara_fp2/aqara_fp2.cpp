#include "aqara_fp2.h"
#include "esphome/core/application.h"
#include "esphome/core/gpio_pin.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "esphome/core/progmem.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace esphome::aqara_fp2 {

ESPHOME_LOG_TAG(TAG, "aqara_fp2");

// Transport framing constants.
static constexpr uint8_t FRAME_SYNC = 0x55;
static constexpr uint8_t FRAME_VER_H = 0x00;
static constexpr uint8_t FRAME_VER_L = 0x01;
static constexpr uint8_t FRAME_HEADER_LEN = 7;  // sync, ver_h, ver_l, seq, opcode, len_h, len_l
// Each target record in a location report is a fixed 14 bytes.
static constexpr uint8_t TARGET_RECORD_LEN = 14;
// Orientation::ORIENTATION_UP, reported when no accelerometer is configured: an upright wall mount.
static constexpr uint8_t ORIENTATION_UP = 0;

static constexpr uint32_t ACK_TIMEOUT_MS = 500;
// A write is sent this many times before the radar is considered to have rejected it.
static constexpr uint8_t MAX_SENDS = 3;
static constexpr uint32_t RESET_PULSE_MS = 100;
// The radar asks for its tilt once, about a second after it starts, and keeps the first answer; the
// boot reset waits this long at most for the accelerometer's first reading.
static constexpr uint32_t ACCEL_WAIT_MS = 5000;
// The question for the tilt this long after the configuration started means that the radar restarted by itself.
static constexpr uint32_t RESTART_DETECT_MS = 5000;
// A frame takes about 1 ms at 890000 baud; a longer gap means bytes were lost.
static constexpr uint32_t RX_BYTE_TIMEOUT_MS = 50;
// Movement events of the MOTION_DETECT report, indexed by value; null for values not seen yet.
// The names follow the Aqara FP1's presence events, which use the same numbering.
static constexpr const char *MOVEMENT_EVENT_TYPES[] = {"enter", "leave", nullptr,    nullptr,
                                                       nullptr, nullptr, "approach", "away"};
static constexpr uint8_t MOVEMENT_LEAVE = 1;
// Zone events of the DETECT_ZONE_MOTION report. ENTERED and LEFT follow the first two, after
// the report of the zone's presence.
static constexpr uint8_t ZONE_EVENT_ENTER = 0x01;
static constexpr uint8_t ZONE_EVENT_LEAVE = 0x02;
static constexpr uint8_t ZONE_EVENT_ENTERED = 0x04;
static constexpr uint8_t ZONE_EVENT_LEFT = 0x08;
// Somebody came near the zone, or went away from it, without being in it
static constexpr uint8_t ZONE_EVENT_APPROACH = 0x10;
static constexpr uint8_t ZONE_EVENT_AWAY = 0x20;
// Postures in a location report; other values: unknown.
static constexpr uint8_t POSTURE_SITTING = 1;
static constexpr uint8_t POSTURE_STANDING = 2;
// Sleep data: one record, sent about every 6 s while somebody is in the bed.
static constexpr uint8_t SLEEP_RECORD_LEN = 12;
static constexpr uint8_t SLEEP_CONFIDENT = 100;
static constexpr uint32_t VITALS_TIMEOUT_MS = 60000;
// After a mode change the radar restarts; it misses writes in the first seconds.
static constexpr uint32_t MODE_RESTART_MS = 3000;
// The radar stores the mode in flash: do not keep writing one it does not start in.
static constexpr uint8_t MAX_MODE_SWITCHES = 3;
// Value bytes of a report shown in the debug log (enough for every non-blob report).
static constexpr size_t REPORT_LOG_BYTES = 8;

// Configuration steps, see build_config_command_().
static constexpr uint8_t ATTRIBUTE_STEPS = 22;
static constexpr uint8_t GRID_STEPS = GRID_TYPE_COUNT;
static constexpr AttrId GRID_ATTRIBUTES[GRID_TYPE_COUNT] = {AttrId::ATTR_ID_INTERFERENCE_MAP,
                                                            AttrId::ATTR_ID_ENTRY_EXIT_MAP, AttrId::ATTR_ID_EDGE_MAP};
static constexpr uint8_t ZONE_ACTIVATION_LIST_SIZE = 32;

// A changed zone or grid is sent this long after its last change: the corners are set one by one.
static constexpr uint32_t ZONE_SETTLE_MS = 1000;

PROGMEM_STRING_TABLE(MountingPositionStrings, "unknown", "wall", "left corner", "right corner");
PROGMEM_STRING_TABLE(SensitivityStrings, "unknown", "low", "medium", "high");

static const char *sleep_state_name(uint8_t state) {
  static constexpr const char *NAMES[] = {"awake", "light", "deep"};
  return state < std::size(NAMES) ? NAMES[state] : "unknown";
}

// Header checksum used by the transport: the low byte of ~(sum - 1) over the 7 header bytes.
static uint8_t header_checksum(const uint8_t *header) {
  uint16_t sum = 0;
  for (uint8_t i = 0; i < FRAME_HEADER_LEN; i++) {
    sum += header[i];
  }
  return static_cast<uint8_t>(~(sum - 1));
}

static void fill_command(FP2Command &cmd, OpCode type, AttrId attr_id, DataType data_type, const uint8_t *value,
                         uint8_t value_len) {
  const auto id = static_cast<uint16_t>(attr_id);
  cmd.type = type;
  cmd.attr_id = attr_id;
  cmd.data[0] = static_cast<uint8_t>(id >> 8);
  cmd.data[1] = static_cast<uint8_t>(id & 0xFF);
  cmd.data[2] = static_cast<uint8_t>(data_type);
  const uint8_t len = std::min<uint8_t>(value_len, MAX_CMD_DATA - 3);
  if (value != nullptr) {
    std::memcpy(cmd.data + 3, value, len);
  }
  cmd.data_len = 3 + len;
}

// Binary attributes carry a 16-bit length before their content.
static void fill_blob(FP2Command &cmd, AttrId attr_id, const uint8_t *content, uint8_t content_len) {
  uint8_t value[MAX_CMD_DATA - 3];
  content_len = std::min<uint8_t>(content_len, sizeof(value) - 2);
  value[0] = 0;
  value[1] = content_len;
  std::memcpy(value + 2, content, content_len);
  fill_command(cmd, OpCode::OP_CODE_WRITE, attr_id, DataType::DATA_TYPE_BINARY, value, content_len + 2);
}

static void fill_uint8(FP2Command &cmd, AttrId attr_id, DataType data_type, uint8_t value) {
  fill_command(cmd, OpCode::OP_CODE_WRITE, attr_id, data_type, &value, 1);
}

static void fill_uint16(FP2Command &cmd, AttrId attr_id, uint16_t value) {
  const uint8_t bytes[2] = {static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value & 0xFF)};
  fill_command(cmd, OpCode::OP_CODE_WRITE, attr_id, DataType::DATA_TYPE_UINT16, bytes, 2);
}

void FP2Component::setup() {
#ifdef USE_SWITCH
  if (this->location_report_switch_ != nullptr) {
    this->location_reporting_active_ =
        this->location_report_switch_->get_initial_state_with_restore_mode().value_or(false);
    this->location_report_switch_->publish_state(this->location_reporting_active_);
  }
#endif
#ifdef USE_SELECT
  if (this->presence_sensitivity_select_ != nullptr) {
    this->presence_sensitivity_ = this->presence_sensitivity_select_->restore(this->presence_sensitivity_);
  }
  for (auto &zone : this->zones_) {
    if (zone.sensitivity_select != nullptr) {
      zone.sensitivity = zone.sensitivity_select->restore(zone.sensitivity);
    }
  }
#endif
#ifdef USE_NUMBER
  for (auto &zone : this->zones_) {
    zone.drawn.restore(zone.grid);
  }
  for (uint8_t type = 0; type < GRID_TYPE_COUNT; type++) {
    this->grids_[type].drawn.restore(this->grids_[type].grid, type == GRID_TYPE_EDGE);
  }
#endif
  this->last_rx_ms_ = millis();
  this->setup_ms_ = this->last_rx_ms_;
#ifdef USE_AQARA_FP2_ACCEL
  if (this->accel_ != nullptr && this->reset_pin_ != nullptr) {
    this->reset_pending_ = true;  // see ACCEL_WAIT_MS; loop() resets once the accelerometer is ready
    return;
  }
#endif
  this->perform_reset_();
}

void FP2Component::perform_reset_() {
  if (this->reset_pin_ == nullptr) {
    return;
  }
  ESP_LOGD(TAG, "Resetting radar");
  setup_output_pin(this->reset_pin_, false);
  // Named, so a reset during a running pulse restarts the full pulse instead of being cut short
  this->set_timeout("radar_reset", RESET_PULSE_MS, [this]() { this->reset_pin_->digital_write(true); });
}

void FP2Component::loop() {
  const uint32_t now = App.get_loop_component_start_time();
#ifdef USE_AQARA_FP2_ACCEL
  if (this->reset_pending_ && (this->accel_->has_reading() || now - this->setup_ms_ >= ACCEL_WAIT_MS)) {
    if (!this->accel_->has_reading()) {
      ESP_LOGW(TAG, "Resetting the radar without an accelerometer reading; its mounting tilt will be wrong");
    }
    this->reset_pending_ = false;
    this->perform_reset_();
  }
#endif
  if (this->available() > 0) {
    this->rx_last_byte_ms_ = now;
    this->read_available([this](uint8_t byte) { this->handle_incoming_byte_(byte); });
  } else if (this->rx_state_ != RxState::RX_STATE_SYNC && now - this->rx_last_byte_ms_ > RX_BYTE_TIMEOUT_MS) {
    // Drop a truncated frame instead of reading the next frame's bytes into it.
    ESP_LOGV(TAG, "Incomplete frame, resynchronizing");
    this->rx_state_ = RxState::RX_STATE_SYNC;
  }

  this->check_radar_timeout_(now);
#ifdef USE_BINARY_SENSOR
  this->expire_motion_(now);
#endif
  if (this->targets_pending_ && now - this->targets_published_ms_ >= this->target_interval_ms_) {
    this->publish_targets_(now);
  }
#ifdef USE_SENSOR
  if (this->vitals_known_ && now - this->vitals_ms_ > VITALS_TIMEOUT_MS) {
    this->vitals_known_ = false;
    this->heart_rate_sensor_.publish_state_unknown();
    this->breathing_rate_sensor_.publish_state_unknown();
  }
#endif
  this->process_commands_(now);
}

// --- Configuration -------------------------------------------------------------------------

void FP2Component::handle_heartbeat_() {
  // A heartbeat from before the boot reset is ignored: the reset would cut the configuration off.
  if (this->config_state_ != ConfigState::CONFIG_STATE_WAIT_HEARTBEAT || this->reset_pending_) {
    return;
  }
  const uint32_t now = App.get_loop_component_start_time();
  if (this->mode_settling_ && now - this->mode_switched_ms_ < MODE_RESTART_MS) {
    return;
  }
  this->mode_settling_ = false;

  if (this->radar_mode_ == RadarMode::RADAR_MODE_UNKNOWN) {
    // The radar reports its mode right after its first heartbeat. Zone detection is not worth waiting
    // for: it is the usual mode, and part of the configuration.
    if (this->mode_ != RadarMode::RADAR_MODE_ZONE_DETECTION && !this->mode_awaited_) {
      this->mode_awaited_ = true;
      return;
    }
    if (this->mode_ == RadarMode::RADAR_MODE_ZONE_DETECTION) {
      this->start_configuration_();
      return;
    }
  } else if (this->radar_mode_ == this->mode_) {
    this->start_configuration_();
    return;
  }

  if (this->mode_switches_ >= MAX_MODE_SWITCHES) {
    this->status_set_warning(LOG_STR("Radar does not start in the configured mode"));
    return;
  }
  ESP_LOGI(TAG, "Radar is in mode %u, switching to %u", static_cast<uint8_t>(this->radar_mode_),
           static_cast<uint8_t>(this->mode_));
  this->mode_switches_++;
  this->config_state_ = ConfigState::CONFIG_STATE_SWITCHING_MODE;
}

void FP2Component::start_configuration_() {
  ESP_LOGD(TAG, "Radar heartbeat, sending configuration");
  this->config_state_ = ConfigState::CONFIG_STATE_SENDING;
  this->config_step_ = 0;
  this->configured_ms_ = App.get_loop_component_start_time();

  // The radar reports changes only, so start from its post-reset state. Location entities stay
  // unknown while location reporting is off.
#ifdef USE_SENSOR
  if (this->location_reporting_active_) {
    this->target_count_sensor_.publish_state_if_not_dup(0);
  }
#endif
#ifdef USE_BINARY_SENSOR
  PUBLISH_STATE(this->presence_binary_sensor_, false);
  PUBLISH_STATE(this->fall_binary_sensor_, false);
  if (this->mode_ != RadarMode::RADAR_MODE_SLEEP) {  // which has no movement reports
    this->set_motion_(this->motion_binary_sensor_, this->motion_timer_, false);
  }
  if (this->target_binary_sensor_ != nullptr && this->location_reporting_active_) {
    this->target_binary_sensor_->publish_state(false);
  }
#endif
  for (auto &grid : this->grids_) {
    grid.changed = false;
    grid.sending = grid.configured;
  }
  for (auto &zone : this->zones_) {
    zone.changed = false;
    zone.sending = true;
    this->reset_zone_state_(zone);
  }
}

// Sends the grids and zones that changed since the configuration, as the stock firmware does when one is
// edited: those steps of the configuration, without a radar reset.
void FP2Component::start_zone_update_(uint32_t now) {
  bool changed = false;
  for (const auto &grid : this->grids_) {
    changed |= grid.changed;
  }
  for (const auto &zone : this->zones_) {
    changed |= zone.changed;
  }
  if (!changed || now - this->zones_changed_ms_ < ZONE_SETTLE_MS) {
    return;
  }
  ESP_LOGD(TAG, "Sending changed areas");
  for (auto &grid : this->grids_) {
    grid.sending = grid.changed;
    grid.changed = false;
  }
  for (auto &zone : this->zones_) {
    zone.sending = zone.changed;
    zone.changed = false;
    if (zone.sending) {
      this->reset_zone_state_(zone);
    }
  }
  this->config_state_ = ConfigState::CONFIG_STATE_SENDING;
  this->config_step_ = ATTRIBUTE_STEPS;
}

// The state of a zone the radar just got: nobody seen yet, or unknown without an area.
void FP2Component::reset_zone_state_(FP2Zone &zone) {
#ifdef USE_BINARY_SENSOR
  if (!zone.is_empty()) {
    PUBLISH_STATE(zone.presence, false);
    this->set_motion_(zone.motion, zone.motion_timer, false);
    return;
  }
  zone.motion_timer.active = false;
  for (auto *sens : {zone.presence, zone.motion}) {
    if (sens != nullptr) {
      sens->invalidate_state();
    }
  }
#endif
}

uint8_t FP2Component::config_step_count_() const {
  // Attributes, grids, map + sensitivity per zone, the activation list, close/away per zone.
  return static_cast<uint8_t>(ATTRIBUTE_STEPS + GRID_STEPS + 3 * this->zones_.size() + 1);
}

// Attribute steps of the configuration, see build_config_command_().
bool FP2Component::build_attribute_command_(uint8_t step, FP2Command &cmd) const {
  const bool zones = this->mode_ == RadarMode::RADAR_MODE_ZONE_DETECTION;
  const bool fall = this->mode_ == RadarMode::RADAR_MODE_FALL_DETECTION;
  const bool sleep = this->mode_ == RadarMode::RADAR_MODE_SLEEP;
  switch (step) {
    // For every mode
    case 0:
      fill_uint8(cmd, AttrId::ATTR_ID_LEFT_RIGHT_REVERSE, DataType::DATA_TYPE_UINT8, this->left_right_reverse_ ? 2 : 0);
      return true;
    case 1:
      fill_uint8(cmd, AttrId::ATTR_ID_WALL_CORNER_POS, DataType::DATA_TYPE_UINT8, this->mounting_position_);
      return true;
    case 2:
      fill_uint8(cmd, AttrId::ATTR_ID_LOCATION_REPORT_ENABLE, DataType::DATA_TYPE_UINT8,
                 this->location_reporting_active_ ? 1 : 0);
      return true;
    // While AI person detection is on, the radar uses the highest sensitivity and refuses another one:
    // it is switched off before the sensitivity, and on after it.
    case 3:
      fill_uint8(cmd, AttrId::ATTR_ID_TARGET_TYPE_ENABLE, DataType::DATA_TYPE_BOOL, 0);
      return zones && !this->ai_person_detection_;
    case 4:
      fill_uint8(cmd, AttrId::ATTR_ID_PRESENCE_DETECT_SENSITIVITY, DataType::DATA_TYPE_UINT8,
                 this->presence_sensitivity_);
      return !sleep;
    case 5:
      fill_uint8(cmd, AttrId::ATTR_ID_TARGET_TYPE_ENABLE, DataType::DATA_TYPE_BOOL, 1);
      return zones && this->ai_person_detection_;
    // Fall detection and sleep
    case 6:
      fill_uint8(cmd, AttrId::ATTR_ID_FALL_SENSITIVITY, DataType::DATA_TYPE_UINT8, this->fall_sensitivity_);
      return fall;
    case 7:
      fill_uint16(cmd, AttrId::ATTR_ID_CEILING_HEIGHT, this->ceiling_height_);
      return !zones && this->ceiling_height_ != 0;
    case 8: {
      uint8_t size[4];
      put_be16(&size[0], this->bed_width_);
      put_be16(&size[2], this->bed_length_);
      fill_command(cmd, OpCode::OP_CODE_WRITE, AttrId::ATTR_ID_SLEEP_BED_SIZE, DataType::DATA_TYPE_UINT32, size,
                   sizeof(size));
      return sleep;
    }
    case 9:
      fill_uint8(cmd, AttrId::ATTR_ID_SLEEP_BED_POSITION, DataType::DATA_TYPE_UINT8, this->bed_position_);
      return sleep;
    case 10:
      fill_uint16(cmd, AttrId::ATTR_ID_MATTRESS_HEIGHT, this->mattress_height_);
      return sleep && this->mattress_height_ != 0;
    // Zone detection
    case 11:
      fill_uint8(cmd, AttrId::ATTR_ID_MONITOR_MODE, DataType::DATA_TYPE_UINT8, 0);
      return zones;
    case 12:
      fill_uint8(cmd, AttrId::ATTR_ID_CLOSING_SETTING, DataType::DATA_TYPE_UINT8, 1);
      return zones;
    case 13:
      fill_uint16(cmd, AttrId::ATTR_ID_ZONE_CLOSE_AWAY_ENABLE, 0x0001);
      return zones;
    case 14:
      fill_uint8(cmd, AttrId::ATTR_ID_PEOPLE_COUNT_REPORT_ENABLE, DataType::DATA_TYPE_BOOL, 1);
      return zones;
    case 15:
      fill_uint8(cmd, AttrId::ATTR_ID_PEOPLE_NUMBER_ENABLE, DataType::DATA_TYPE_BOOL, 1);
      return zones;
    case 16:
      fill_uint8(cmd, AttrId::ATTR_ID_DWELL_TIME_ENABLE, DataType::DATA_TYPE_UINT8, 0);
      return zones;
    case 17:
      fill_uint8(cmd, AttrId::ATTR_ID_WALK_DISTANCE_ENABLE, DataType::DATA_TYPE_UINT8, 0);
      return zones;
    // Steps 18 and 19 follow the stock firmware's start-up sequence; nothing here uses the
    // thermal reports they enable (larger ones are acknowledged without being processed).
    case 18:
      fill_uint8(cmd, AttrId::ATTR_ID_THERMO_EN, DataType::DATA_TYPE_BOOL, 1);
      return zones;
    case 19:
      fill_uint8(cmd, AttrId::ATTR_ID_THERMO_DATA, DataType::DATA_TYPE_UINT8, 1);
      return zones;
    case 20:
      fill_uint8(cmd, AttrId::ATTR_ID_POSTURE_REPORT_ENABLE, DataType::DATA_TYPE_BOOL, 1);
      return zones && this->posture_reporting_;
    // The radar sends no presence or motion reports until the work mode is written; the stock
    // firmware writes 3. The other modes are written before the configuration (handle_heartbeat_()).
    default:
      fill_uint8(cmd, AttrId::ATTR_ID_WORK_MODE, DataType::DATA_TYPE_UINT8,
                 static_cast<uint8_t>(RadarMode::RADAR_MODE_ZONE_DETECTION));
      return zones;
  }
}

// Fills `cmd` with configuration step `step`. Returns false for a step that does not apply (another
// mode, an unconfigured grid), which is then skipped.
bool FP2Component::build_config_command_(uint8_t step, FP2Command &cmd) const {
  if (step < ATTRIBUTE_STEPS) {
    return this->build_attribute_command_(step, cmd);
  }
  if (this->mode_ != RadarMode::RADAR_MODE_ZONE_DETECTION) {
    return false;  // no grids and zones
  }
  step -= ATTRIBUTE_STEPS;

  if (step < GRID_STEPS) {
    const LabelGrid &grid = this->grids_[step];
    fill_blob(cmd, GRID_ATTRIBUTES[step], grid.grid.data(), GRID_SIZE);
    return grid.sending;
  }
  step -= GRID_STEPS;

  const uint8_t zone_count = this->zones_.size();
  if (step < 2 * zone_count) {
    const uint8_t index = step / 2;
    const FP2Zone &zone = this->zones_[index];
    if (!zone.sending) {
      return false;
    }
    const uint8_t zone_id = index + 1;
    if (step % 2 == 0) {
      uint8_t content[1 + GRID_SIZE];
      content[0] = zone_id;
      std::copy(zone.grid.begin(), zone.grid.end(), content + 1);
      fill_blob(cmd, AttrId::ATTR_ID_ZONE_MAP, content, sizeof(content));
    } else {
      fill_uint16(cmd, AttrId::ATTR_ID_ZONE_SENSITIVITY, (zone_id << 8) | zone.sensitivity);
    }
    return true;
  }
  step -= 2 * zone_count;

  if (step == 0) {
    uint8_t activations[ZONE_ACTIVATION_LIST_SIZE] = {0};
    for (uint8_t zone_id = 1; zone_id <= zone_count; zone_id++) {
      if (!this->zones_[zone_id - 1].is_empty()) {
        activations[zone_id] = zone_id;
      }
    }
    fill_blob(cmd, AttrId::ATTR_ID_ZONE_ACTIVATION_LIST, activations, sizeof(activations));
    return true;
  }
  step -= 1;

  if (!this->zones_[step].sending) {
    return false;
  }
  fill_uint16(cmd, AttrId::ATTR_ID_ZONE_CLOSE_AWAY_ENABLE, ((step + 1) << 8) | 1);
  return true;
}

// --- Outgoing commands ---------------------------------------------------------------------

bool FP2Component::enqueue_write_(AttrId attr_id, DataType data_type, const uint8_t *value, uint8_t value_len) {
  if (this->queue_count_ >= CMD_QUEUE_SIZE) {
    ESP_LOGW(TAG, "Command queue full, dropping 0x%04X", static_cast<uint16_t>(attr_id));
    this->status_set_warning(LOG_STR("Command queue full"));
    return false;
  }

  const uint8_t index = (this->queue_head_ + this->queue_count_) % CMD_QUEUE_SIZE;
  this->queue_count_++;
  fill_command(this->queue_[index], OpCode::OP_CODE_WRITE, attr_id, data_type, value, value_len);
  return true;
}

void FP2Component::process_commands_(uint32_t now) {
  // A write is in flight: wait for its ACK and resend on timeout.
  if (this->inflight_active_) {
    if (now - this->last_command_sent_ms_ <= ACK_TIMEOUT_MS) {
      return;
    }
    if (this->inflight_sends_ >= MAX_SENDS) {
      this->command_failed_();
      return;
    }
    ESP_LOGD(TAG, "No ACK for 0x%04X, resending", static_cast<uint16_t>(this->inflight_.attr_id));
    this->send_inflight_(now);
    return;
  }

  // Runtime writes go before the next configuration step.
  if (this->queue_count_ > 0) {
    this->inflight_ = this->queue_[this->queue_head_];
    this->queue_head_ = (this->queue_head_ + 1) % CMD_QUEUE_SIZE;
    this->queue_count_--;
    this->inflight_is_config_ = false;
    this->inflight_sends_ = 0;
    this->send_inflight_(now);
    return;
  }

  if (this->config_state_ == ConfigState::CONFIG_STATE_SWITCHING_MODE) {
    fill_uint8(this->inflight_, AttrId::ATTR_ID_WORK_MODE, DataType::DATA_TYPE_UINT8,
               static_cast<uint8_t>(this->mode_));
    this->inflight_is_config_ = true;
    this->inflight_sends_ = 0;
    this->send_inflight_(now);
    return;
  }
  if (this->config_state_ == ConfigState::CONFIG_STATE_DONE) {
    this->start_zone_update_(now);
  }
  if (this->config_state_ != ConfigState::CONFIG_STATE_SENDING) {
    return;
  }
  const uint8_t step_count = this->config_step_count_();
  while (this->config_step_ < step_count) {
    if (this->build_config_command_(this->config_step_++, this->inflight_)) {
      this->inflight_is_config_ = true;
      this->inflight_sends_ = 0;
      this->send_inflight_(now);
      return;
    }
  }
  // The last configuration write has been acknowledged.
  this->config_state_ = ConfigState::CONFIG_STATE_DONE;
  ESP_LOGD(TAG, "Radar configured");
  this->status_clear_warning();
}

void FP2Component::send_inflight_(uint32_t now) {
  this->send_frame_(this->inflight_);
  this->last_command_sent_ms_ = now;
  this->inflight_sends_++;
  this->inflight_active_ = true;
}

void FP2Component::send_reply_(OpCode type, AttrId attr_id, DataType data_type, const uint8_t *value,
                               uint8_t value_len) {
  FP2Command cmd;
  fill_command(cmd, type, attr_id, data_type, value, value_len);
  this->send_frame_(cmd);
}

void FP2Component::send_frame_(const FP2Command &cmd) {
  uint8_t frame[FRAME_HEADER_LEN + 1 + MAX_CMD_DATA + 2];
  uint8_t pos = 0;
  frame[pos++] = FRAME_SYNC;
  frame[pos++] = FRAME_VER_H;
  frame[pos++] = FRAME_VER_L;
  frame[pos++] = this->tx_seq_++;
  frame[pos++] = static_cast<uint8_t>(cmd.type);
  frame[pos++] = 0;  // length high byte: commands are always shorter than 256 bytes
  frame[pos++] = cmd.data_len;
  frame[pos] = header_checksum(frame);
  pos++;
  std::memcpy(frame + pos, cmd.data, cmd.data_len);
  pos += cmd.data_len;

  const uint16_t crc = crc16(frame, pos);
  frame[pos++] = static_cast<uint8_t>(crc & 0xFF);
  frame[pos++] = static_cast<uint8_t>(crc >> 8);

  this->write_array(frame, pos);
}

void FP2Component::command_failed_() {
  this->inflight_active_ = false;
  ESP_LOGW(TAG, "Radar did not acknowledge 0x%04X", static_cast<uint16_t>(this->inflight_.attr_id));
  if (this->inflight_is_config_) {
    // Never continue with a half-applied configuration: start over on the next heartbeat.
    this->config_state_ = ConfigState::CONFIG_STATE_WAIT_HEARTBEAT;
    this->status_set_warning(LOG_STR("Radar configuration failed, retrying on next heartbeat"));
  } else {
    this->status_set_warning(LOG_STR("Radar did not acknowledge a command"));
    this->revert_inflight_();
  }
}

void FP2Component::revert_inflight_() {
  if (this->inflight_.attr_id == AttrId::ATTR_ID_LOCATION_REPORT_ENABLE) {
    this->revert_location_reporting_();
  } else if (this->inflight_.attr_id == AttrId::ATTR_ID_PRESENCE_DETECT_SENSITIVITY) {
    this->revert_sensitivity_(0, this->inflight_.data[3]);
  } else if (this->inflight_.attr_id == AttrId::ATTR_ID_ZONE_SENSITIVITY) {
    this->revert_sensitivity_(this->inflight_.data[3], this->inflight_.data[4]);
  }
}

// The radar answered the write in `inflight_`.
void FP2Component::write_acknowledged_(bool accepted) {
  this->inflight_active_ = false;
  const AttrId attr_id = this->inflight_.attr_id;
  if (!accepted) {
    const auto id = static_cast<uint16_t>(attr_id);
    if (this->inflight_is_config_) {
      // Some radar firmware refuses settings that others take; the rest still applies
      ESP_LOGD(TAG, "Radar refused 0x%04X", id);
    } else {
      ESP_LOGW(TAG, "Radar refused 0x%04X", id);
      this->revert_inflight_();
    }
  } else if (attr_id == AttrId::ATTR_ID_LOCATION_REPORT_ENABLE) {
    this->location_reporting_confirmed_ = this->inflight_.data[3] != 0;
  } else if (attr_id == AttrId::ATTR_ID_PRESENCE_DETECT_SENSITIVITY) {
    this->confirmed_sensitivity_(0) = this->inflight_.data[3];
  } else if (attr_id == AttrId::ATTR_ID_ZONE_SENSITIVITY) {
    this->confirmed_sensitivity_(this->inflight_.data[3]) = this->inflight_.data[4];
  }
  if (this->config_state_ == ConfigState::CONFIG_STATE_SWITCHING_MODE && attr_id == AttrId::ATTR_ID_WORK_MODE) {
    // The radar restarts now and is configured on a later heartbeat
    if (accepted) {
      this->radar_mode_ = this->mode_;
    }
    this->mode_settling_ = true;
    this->mode_switched_ms_ = App.get_loop_component_start_time();
    this->config_state_ = ConfigState::CONFIG_STATE_WAIT_HEARTBEAT;
  }
  if (!this->inflight_is_config_ && this->config_state_ == ConfigState::CONFIG_STATE_DONE) {
    this->status_clear_warning();
  }
}

// A location report write was dropped or not acknowledged: go back to the last state the radar
// acknowledged, so the switch, this component and the radar agree.
void FP2Component::revert_location_reporting_() {
  this->location_reporting_active_ = this->location_reporting_confirmed_;
#ifdef USE_SWITCH
  if (this->location_report_switch_ != nullptr) {
    this->location_report_switch_->publish_state(this->location_reporting_confirmed_);
  }
#endif
  // Reports may have been published while the write was being retried.
  if (!this->location_reporting_confirmed_) {
    this->publish_location_unknown_();
  }
}

// --- Sensitivity ----------------------------------------------------------------------------

uint8_t &FP2Component::confirmed_sensitivity_(uint8_t zone_id) {
  return zone_id == 0 ? this->presence_sensitivity_confirmed_ : this->zones_[zone_id - 1].sensitivity_confirmed;
}

void FP2Component::set_sensitivity(uint8_t zone_id, uint8_t sensitivity) {
#ifdef USE_SELECT
  if (zone_id > this->zones_.size()) {
    return;
  }
  this->apply_sensitivity_(zone_id, sensitivity);
  // While waiting for a heartbeat it is sent with the configuration.
  if (this->config_state_ == ConfigState::CONFIG_STATE_WAIT_HEARTBEAT) {
    return;
  }
  const uint8_t value[2] = {zone_id, sensitivity};
  const bool queued =
      zone_id == 0
          ? this->enqueue_write_(AttrId::ATTR_ID_PRESENCE_DETECT_SENSITIVITY, DataType::DATA_TYPE_UINT8, &value[1], 1)
          : this->enqueue_write_(AttrId::ATTR_ID_ZONE_SENSITIVITY, DataType::DATA_TYPE_UINT16, value, sizeof(value));
  if (!queued) {
    this->revert_sensitivity_(zone_id, sensitivity);
  }
#endif
}

#ifdef USE_SELECT
void FP2Component::apply_sensitivity_(uint8_t zone_id, uint8_t sensitivity) {
  SensitivitySelect *select;
  if (zone_id == 0) {
    this->presence_sensitivity_ = sensitivity;
    select = this->presence_sensitivity_select_;
  } else {
    FP2Zone &zone = this->zones_[zone_id - 1];
    zone.sensitivity = sensitivity;
    select = zone.sensitivity_select;
  }
  if (select != nullptr) {
    select->save(sensitivity);
  }
}
#endif

// The radar did not take `rejected`: go back to the last sensitivity it acknowledged, unless another
// one was chosen meanwhile.
void FP2Component::revert_sensitivity_(uint8_t zone_id, uint8_t rejected) {
#ifdef USE_SELECT
  const uint8_t current = zone_id == 0 ? this->presence_sensitivity_ : this->zones_[zone_id - 1].sensitivity;
  const uint8_t confirmed = this->confirmed_sensitivity_(zone_id);
  if (current == rejected && confirmed != 0) {
    this->apply_sensitivity_(zone_id, confirmed);
  }
#endif
}

// --- Zone areas -----------------------------------------------------------------------------

static bool is_empty_grid(const GridMap &grid) {
  return std::all_of(grid.begin(), grid.end(), [](uint8_t cells) { return cells == 0; });
}

bool FP2Zone::is_empty() const { return is_empty_grid(this->grid); }

#ifdef USE_NUMBER
bool ZoneArea::is_valid() const { return std::max({this->x1, this->y1, this->x2, this->y2}) <= GRID_CELLS; }

GridMap ZoneArea::to_grid(bool outside) const {
  GridMap grid{};
  if (std::min({this->x1, this->y1, this->x2, this->y2}) == 0) {
    return grid;
  }
  uint16_t columns = 0;
  for (uint8_t x = std::min(this->x1, this->x2); x <= std::max(this->x1, this->x2); x++) {
    columns |= 1U << (16 - GRID_COL_OFFSET - x);  // bit 15 is column 0 of the map
  }
  for (uint8_t y = std::min(this->y1, this->y2); y <= std::max(this->y1, this->y2); y++) {
    put_be16(&grid[(y - 1) * 2], columns);
  }
  if (outside) {
    for (auto &cells : grid) {
      cells = ~cells;
    }
  }
  return grid;
}

ZoneArea ZoneArea::from_grid(const GridMap &grid, bool outside) {
  ZoneArea area{};
  if (is_empty_grid(grid)) {
    return area;
  }
  for (uint8_t y = 1; y <= GRID_CELLS; y++) {
    const uint16_t columns = encode_uint16(grid[(y - 1) * 2], grid[(y - 1) * 2 + 1]);
    for (uint8_t x = 1; x <= GRID_CELLS; x++) {
      if (((columns & (1U << (16 - GRID_COL_OFFSET - x))) != 0) == outside) {
        continue;
      }
      area.x1 = area.x1 == 0 ? x : std::min(area.x1, x);
      area.y1 = area.y1 == 0 ? y : area.y1;
      area.x2 = std::max(area.x2, x);
      area.y2 = y;
    }
  }
  return area;
}

void DrawnArea::restore(GridMap &grid, bool outside) {
  if (this->numbers.x1 == nullptr) {
    return;
  }
  this->pref = this->numbers.x1->make_entity_preference<ZoneArea>();
  ZoneArea stored;
  if (this->pref.load(&stored) && stored.is_valid()) {
    this->area = stored;
    grid = stored.to_grid(outside);
  } else {
    this->area = ZoneArea::from_grid(grid, outside);
  }
  this->numbers.x1->publish_state(this->area.x1);
  this->numbers.y1->publish_state(this->area.y1);
  this->numbers.x2->publish_state(this->area.x2);
  this->numbers.y2->publish_state(this->area.y2);
}

bool DrawnArea::update(GridMap &grid, bool outside) {
  auto cell = [](const number::Number *corner) { return static_cast<uint8_t>(std::lround(corner->state)); };
  const ZoneArea drawn{cell(this->numbers.x1), cell(this->numbers.y1), cell(this->numbers.x2), cell(this->numbers.y2)};
  if (drawn == this->area) {
    return false;
  }
  this->area = drawn;
  this->pref.save(&drawn);
  const GridMap cells = drawn.to_grid(outside);
  if (cells == grid) {
    return false;  // still incomplete
  }
  grid = cells;
  return true;
}

void FP2Component::update_zone_area(uint8_t zone) {
  FP2Zone &target = this->zones_[zone];
  // While waiting for a heartbeat it is sent with the configuration.
  if (target.drawn.update(target.grid) && this->config_state_ != ConfigState::CONFIG_STATE_WAIT_HEARTBEAT) {
    target.changed = true;
    this->zones_changed_ms_ = App.get_loop_component_start_time();
  }
}

void FP2Component::update_grid_area(uint8_t type) {
  LabelGrid &target = this->grids_[type];
  if (target.drawn.update(target.grid, type == GRID_TYPE_EDGE) &&
      this->config_state_ != ConfigState::CONFIG_STATE_WAIT_HEARTBEAT) {
    target.changed = true;
    this->zones_changed_ms_ = App.get_loop_component_start_time();
  }
}
#endif

// --- Radar watchdog ------------------------------------------------------------------------

void FP2Component::restart_radar() {
  ESP_LOGI(TAG, "Restarting radar");
  this->reset_pending_ = false;
  this->mode_switches_ = 0;
  this->forget_radar_state_();
  this->rx_state_ = RxState::RX_STATE_SYNC;
  this->last_rx_ms_ = App.get_loop_component_start_time();
  this->radar_lost_ = false;
  this->perform_reset_();
}

void FP2Component::reset_presence() {
  // Before the configuration nobody is tracked
  if (this->config_state_ != ConfigState::CONFIG_STATE_DONE) {
    ESP_LOGW(TAG, "Presence not reset: the radar is not configured");
    return;
  }
  ESP_LOGI(TAG, "Resetting presence");
  const uint8_t value = 1;
  this->enqueue_write_(AttrId::ATTR_ID_RESET_PRESENCE, DataType::DATA_TYPE_BOOL, &value, 1);
}

// The radar reports its mode when it starts.
void FP2Component::handle_work_mode_(RadarMode mode) {
  const RadarMode previous = this->radar_mode_;
  this->radar_mode_ = mode;
  if (mode == this->mode_) {
    this->mode_switches_ = 0;
    if (previous == mode) {
      this->check_radar_restart_();
      return;
    }
    if (previous != RadarMode::RADAR_MODE_UNKNOWN || this->config_step_ < ATTRIBUTE_STEPS) {
      return;
    }
  }
  if (this->config_state_ == ConfigState::CONFIG_STATE_SENDING ||
      this->config_state_ == ConfigState::CONFIG_STATE_DONE) {
    ESP_LOGI(TAG, "Radar started in mode %u, reconfiguring on next heartbeat", static_cast<uint8_t>(mode));
    this->forget_radar_state_();
  }
}

void FP2Component::forget_radar_state_() {
  this->config_state_ = ConfigState::CONFIG_STATE_WAIT_HEARTBEAT;
  this->inflight_active_ = false;
  this->queue_count_ = 0;
  this->publish_unknown_states_();
}

// The radar asks for its mounting tilt only when it starts (for its orientation every 36 s). Asked
// again while it is configured, it restarted by itself, faster than the radar timeout, and lost its
// configuration.
void FP2Component::check_radar_restart_() {
  if (this->config_state_ != ConfigState::CONFIG_STATE_DONE ||
      App.get_loop_component_start_time() - this->configured_ms_ < RESTART_DETECT_MS) {
    return;
  }
  ESP_LOGW(TAG, "The radar restarted, reconfiguring on next heartbeat");
  this->forget_radar_state_();
}

void FP2Component::check_radar_timeout_(uint32_t now) {
  if (this->radar_timeout_ms_ == 0 || this->radar_lost_ || now - this->last_rx_ms_ <= this->radar_timeout_ms_) {
    return;
  }
  this->radar_lost_ = true;
  this->status_set_warning(LOG_STR("No data from radar, reconfiguring on next heartbeat"));
  this->forget_radar_state_();
}

void FP2Component::publish_unknown_states_() {
#ifdef USE_BINARY_SENSOR
  for (auto *sens : {this->presence_binary_sensor_, this->motion_binary_sensor_, this->fall_binary_sensor_}) {
    if (sens != nullptr) {
      sens->invalidate_state();
    }
  }
  this->motion_timer_.active = false;
  for (auto &zone : this->zones_) {
    if (zone.presence != nullptr) {
      zone.presence->invalidate_state();
    }
    if (zone.motion != nullptr) {
      zone.motion->invalidate_state();
    }
    zone.motion_timer.active = false;
  }
#endif
#ifdef USE_SENSOR
  this->radar_temperature_sensor_.publish_state_unknown();
#endif
  this->publish_sleep_unknown_();
  this->publish_location_unknown_();
}

void FP2Component::publish_sleep_unknown_() {
  this->vitals_known_ = false;
#ifdef USE_SENSOR
  this->heart_rate_sensor_.publish_state_unknown();
  this->breathing_rate_sensor_.publish_state_unknown();
#endif
#ifdef USE_TEXT_SENSOR
  // Text sensors have no unknown state
  if (this->sleep_state_text_sensor_ != nullptr && this->sleep_state_text_sensor_->state != "none") {
    this->sleep_state_text_sensor_->publish_state("none");
  }
#endif
}

void FP2Component::publish_location_unknown_() {
  this->target_records_ = 0;
  this->publish_targets_(App.get_loop_component_start_time());
#ifdef USE_SENSOR
  this->target_count_sensor_.publish_state_unknown();
#endif
#ifdef USE_BINARY_SENSOR
  if (this->target_binary_sensor_ != nullptr) {
    this->target_binary_sensor_->invalidate_state();
  }
#endif
}

// --- Incoming frame decoder ----------------------------------------------------------------

void FP2Component::handle_incoming_byte_(uint8_t byte) {
  switch (this->rx_state_) {
    case RxState::RX_STATE_SYNC:
      if (byte == FRAME_SYNC) {
        this->rx_header_[0] = byte;
        this->rx_header_pos_ = 1;
        this->rx_state_ = RxState::RX_STATE_HEADER;
      }
      return;
    case RxState::RX_STATE_HEADER: {
      const uint8_t pos = this->rx_header_pos_++;
      this->rx_header_[pos] = byte;
      if ((pos == 1 && byte != FRAME_VER_H) || (pos == 2 && byte != FRAME_VER_L)) {
        this->rx_state_ = RxState::RX_STATE_SYNC;
        return;
      }
      if (pos < FRAME_HEADER_LEN) {
        return;
      }
      if (byte != header_checksum(this->rx_header_.data())) {
        ESP_LOGV(TAG, "Header checksum mismatch");
        this->rx_state_ = RxState::RX_STATE_SYNC;
        return;
      }
      // A frame too long to process is still read to its end (and its CRC checked) rather than
      // resynchronizing in the middle of it; only an implausible length resynchronizes at once.
      this->rx_len_ = encode_uint16(this->rx_header_[5], this->rx_header_[6]);
      if (this->rx_len_ > MAX_RX_FRAME_PAYLOAD) {
        ESP_LOGW(TAG, "Implausible frame length %u, resynchronizing", this->rx_len_);
        this->rx_state_ = RxState::RX_STATE_SYNC;
        return;
      }
      this->rx_pos_ = 0;
      this->rx_crc_calc_ = crc16(this->rx_header_.data(), this->rx_header_.size());
      this->rx_state_ = this->rx_len_ == 0 ? RxState::RX_STATE_CRC_L : RxState::RX_STATE_PAYLOAD;
      return;
    }
    case RxState::RX_STATE_PAYLOAD:
      if (this->rx_pos_ < MAX_RX_PAYLOAD) {
        this->rx_payload_[this->rx_pos_] = byte;
      }
      this->rx_crc_calc_ = crc16(&byte, 1, this->rx_crc_calc_);
      if (++this->rx_pos_ >= this->rx_len_) {
        this->rx_state_ = RxState::RX_STATE_CRC_L;
      }
      return;
    case RxState::RX_STATE_CRC_L:
      this->rx_crc_ = byte;
      this->rx_state_ = RxState::RX_STATE_CRC_H;
      return;
    case RxState::RX_STATE_CRC_H: {
      this->rx_crc_ |= static_cast<uint16_t>(byte) << 8;
      this->rx_state_ = RxState::RX_STATE_SYNC;
      if (this->rx_crc_calc_ != this->rx_crc_) {
        ESP_LOGW(TAG, "Frame CRC mismatch");
        return;
      }
      this->last_rx_ms_ = App.get_loop_component_start_time();
      this->radar_lost_ = false;
      if (this->rx_len_ < 2) {
        return;
      }
      const auto op = static_cast<OpCode>(this->rx_header_[4]);
      const auto attr_id = static_cast<AttrId>(encode_uint16(this->rx_payload_[0], this->rx_payload_[1]));
      if (this->rx_len_ > MAX_RX_PAYLOAD) {
        // Not processed, but a report must still be acknowledged or the radar keeps resending it.
        ESP_LOGD(TAG, "Ignoring 0x%04X: %u bytes is more than %u", static_cast<uint16_t>(attr_id), this->rx_len_,
                 MAX_RX_PAYLOAD);
        if (op == OpCode::OP_CODE_REPORT) {
          this->send_reply_(OpCode::OP_CODE_ACK, attr_id, DataType::DATA_TYPE_VOID, nullptr, 0);
        }
        return;
      }
      this->handle_frame_(op, attr_id);
      return;
    }
  }
}

void FP2Component::handle_frame_(OpCode op, AttrId attr_id) {
  switch (op) {
    case OpCode::OP_CODE_ACK:
      if (this->inflight_active_ && this->inflight_.attr_id == attr_id) {
        // Payload: [attr 2][type 0x00][status], status 0 = accepted
        this->write_acknowledged_(this->rx_len_ < 4 || this->rx_payload_[3] == 0);
      }
      return;
    case OpCode::OP_CODE_REPORT:
      this->handle_report_(attr_id);
      return;
    case OpCode::OP_CODE_RESPONSE:
      // A response carrying only an attribute id is the radar asking us for a value.
      if (this->rx_len_ == 2) {
        this->handle_radar_query_(attr_id);
      }
      return;
    default:
      return;
  }
}

void FP2Component::handle_report_(AttrId attr_id) {
  const uint8_t *payload = this->rx_payload_;
  const uint16_t len = this->rx_len_;

  // Every report except the heartbeat must be acknowledged.
  if (attr_id == AttrId::ATTR_ID_RADAR_SW_VERSION) {
    this->handle_heartbeat_();
#ifdef USE_TEXT_SENSOR
    if (this->radar_version_text_sensor_ != nullptr && len == 4 && payload[2] == 0x00) {
      char buf[4];
      snprintf(buf, sizeof(buf), "%u", payload[3]);
      if (this->radar_version_text_sensor_->state != buf) {
        this->radar_version_text_sensor_->publish_state(buf);
      }
    }
#endif
    return;
  }
  this->send_reply_(OpCode::OP_CODE_ACK, attr_id, DataType::DATA_TYPE_VOID, nullptr, 0);

  // Raw report (type tag and value), except the frequent location reports: the value formats were
  // reverse-engineered and are not all confirmed on hardware.
  if (attr_id != AttrId::ATTR_ID_LOCATION_TRACKING_DATA) {
    char hex[format_hex_pretty_size(REPORT_LOG_BYTES)];
    ESP_LOGD(TAG, "Report 0x%04X: %s", static_cast<uint16_t>(attr_id), format_hex_pretty_to(hex, payload + 2, len - 2));
  }

  switch (attr_id) {
#ifdef USE_BINARY_SENSOR
    case AttrId::ATTR_ID_PRESENCE_DETECT:
      if (len == 4 && payload[2] == 0x00) {
        const bool present = payload[3] != 0;
        PUBLISH_STATE(this->presence_binary_sensor_, present);
        if (!present) {
          this->set_motion_(this->motion_binary_sensor_, this->motion_timer_, false);
        }
      }
      return;
    case AttrId::ATTR_ID_SLEEP_PRESENCE:
      if (len == 4 && payload[2] == 0x00) {
        const bool in_bed = payload[3] != 0;
        PUBLISH_STATE(this->presence_binary_sensor_, in_bed);
        if (!in_bed) {
          this->publish_sleep_unknown_();
        }
      }
      return;
    case AttrId::ATTR_ID_FALL_DETECT:
      if (len == 4 && payload[2] == 0x00) {
        PUBLISH_STATE(this->fall_binary_sensor_, payload[3] != 0);
      }
      return;
#endif
#ifdef USE_TEXT_SENSOR
    case AttrId::ATTR_ID_SLEEP_STATE:
      if (len == 4 && payload[2] == 0x00 && this->sleep_state_text_sensor_ != nullptr) {
        this->sleep_state_text_sensor_->publish_state(sleep_state_name(payload[3]));
      }
      return;
#endif
    case AttrId::ATTR_ID_SLEEP_DATA:
      // Payload: [attr 2][type 0x06][blob len 2][record 12]
      if (len == 5 + SLEEP_RECORD_LEN && payload[2] == 0x06) {
        this->handle_sleep_data_(payload + 5);
      }
      return;
    case AttrId::ATTR_ID_WORK_MODE:
      if (len == 4 && payload[2] == 0x00) {
        this->handle_work_mode_(static_cast<RadarMode>(payload[3]));
      }
      return;
    case AttrId::ATTR_ID_ZONE_PRESENCE:
    case AttrId::ATTR_ID_DETECT_ZONE_MOTION:
      // Payload: [attr 2][type 0x01][zone id][state]
      if (len >= 5 && payload[2] == 0x01) {
        this->handle_zone_report_(attr_id, payload[3], payload[4]);
      }
      return;
    case AttrId::ATTR_ID_MOTION_DETECT:
      if (len == 4 && payload[2] == 0x00) {
        this->handle_movement_(payload[3]);
      }
      return;
#ifdef USE_SENSOR
    case AttrId::ATTR_ID_TEMPERATURE:
      if (len == 5 && payload[2] == 0x01) {
        this->radar_temperature_sensor_.publish_state_if_not_dup(
            static_cast<int16_t>(encode_uint16(payload[3], payload[4])));
      }
      return;
#endif
    case AttrId::ATTR_ID_LOCATION_TRACKING_DATA:
      this->handle_location_report_();
      return;
    default:
      return;
  }
}

void FP2Component::handle_zone_report_(AttrId attr_id, uint8_t zone_id, uint8_t state) {
  if (zone_id == 0 || zone_id > this->zones_.size()) {
    return;
  }
  FP2Zone &zone = this->zones_[zone_id - 1];
  if (zone.is_empty()) {
    return;
  }
  if (attr_id == AttrId::ATTR_ID_ZONE_PRESENCE) {
#ifdef USE_BINARY_SENSOR
    PUBLISH_STATE(zone.presence, state != 0);
    if (state == 0) {
      this->set_motion_(zone.motion, zone.motion_timer, false);
    }
#endif
    return;
  }

  const char *event_type = nullptr;
  switch (state) {
    case ZONE_EVENT_ENTER:
      event_type = "enter";
      break;
    case ZONE_EVENT_LEAVE:
      event_type = "leave";
      break;
    case ZONE_EVENT_APPROACH:
      event_type = "approach";
      break;
    case ZONE_EVENT_AWAY:
      event_type = "away";
      break;
    default:
      break;
  }
#ifdef USE_EVENT
  if (zone.movement != nullptr && event_type != nullptr) {
    zone.movement->trigger(event_type);
  }
#endif
#ifdef USE_BINARY_SENSOR
  // Approach and away are about somebody outside the zone
  if (state == ZONE_EVENT_ENTER || state == ZONE_EVENT_ENTERED) {
    this->set_motion_(zone.motion, zone.motion_timer, true);
  } else if (state == ZONE_EVENT_LEAVE || state == ZONE_EVENT_LEFT) {
    this->set_motion_(zone.motion, zone.motion_timer, false);
  }
#endif
}

// Record: slot, 0, 0, heart rate, 0, its confidence, breathing rate, 0, its confidence, state, stage, event.
// The radar fills in 70 and 15 per minute until it measures a rate; only full confidence is a reading.
void FP2Component::handle_sleep_data_(const uint8_t *data) {
#ifdef USE_SENSOR
  auto publish = [](sensor::SensorWithDedup<uint8_t> &sens, uint8_t rate, uint8_t confidence) {
    if (rate != 0 && confidence == SLEEP_CONFIDENT) {
      sens.publish_state_if_not_dup(rate);
    } else {
      sens.publish_state_unknown();
    }
  };
  const bool somebody = data[11] != 0;
  publish(this->heart_rate_sensor_, somebody ? data[3] : 0, data[5]);
  publish(this->breathing_rate_sensor_, somebody ? data[6] : 0, data[8]);
  this->vitals_known_ = true;
  this->vitals_ms_ = App.get_loop_component_start_time();
#endif
}

void FP2Component::handle_location_report_() {
  if (!this->location_reporting_active_) {
    return;
  }
  const uint8_t *payload = this->rx_payload_;
  // Payload: [attr 2][type 0x06][blob len 2][count 1][target record 14]...
  if (this->rx_len_ < 6 || payload[2] != static_cast<uint8_t>(DataType::DATA_TYPE_BINARY)) {
    return;
  }
  const uint8_t count = std::min(payload[5], MAX_TARGETS);

  uint8_t records = 0;
  for (uint16_t offset = 6; records < count && offset + TARGET_RECORD_LEN <= this->rx_len_;
       offset += TARGET_RECORD_LEN) {
    // Record layout: slot(1) x(2) y(2) z(2) speed(2) snr(2) classification(1) posture(1) zone(1).
    const uint8_t *record = payload + offset;
    this->targets_[records++] = {static_cast<int16_t>(encode_uint16(record[1], record[2])),
                                 static_cast<int16_t>(encode_uint16(record[3], record[4])),
                                 static_cast<int16_t>(encode_uint16(record[5], record[6])),
                                 static_cast<int16_t>(encode_uint16(record[7], record[8])),
                                 record[11],
                                 record[12]};
  }
  // A target that appears or disappears is published at once; positions wait for the interval.
  const uint32_t now = App.get_loop_component_start_time();
  const bool changed = records != this->target_records_;
  this->target_records_ = records;
  if (changed || now - this->targets_published_ms_ >= this->target_interval_ms_) {
    this->publish_targets_(now);
  } else {
    this->targets_pending_ = true;  // loop() publishes the last position
  }
#ifdef USE_SENSOR
  this->target_count_sensor_.publish_state_if_not_dup(count);
#endif
#ifdef USE_BINARY_SENSOR
  PUBLISH_STATE(this->target_binary_sensor_, count > 0);
#endif
}

void FP2Component::publish_targets_(uint32_t now) {
  this->targets_pending_ = false;
  this->targets_published_ms_ = now;
#ifdef USE_TEXT_SENSOR
  this->publish_postures_();
#endif
#ifdef USE_SENSOR
  for (uint8_t i = 0; i < MAX_TARGETS; i++) {
    if (i < this->target_records_) {
      const Target &target = this->targets_[i];
      this->target_x_sensors_[i].publish_state_if_not_dup(target.x);
      this->target_y_sensors_[i].publish_state_if_not_dup(target.y);
      this->target_z_sensors_[i].publish_state_if_not_dup(target.z);
      this->target_speed_sensors_[i].publish_state_if_not_dup(target.speed);
      this->target_classification_sensors_[i].publish_state_if_not_dup(target.classification);
    } else {
      this->target_x_sensors_[i].publish_state_unknown();
      this->target_y_sensors_[i].publish_state_unknown();
      this->target_z_sensors_[i].publish_state_unknown();
      this->target_speed_sensors_[i].publish_state_unknown();
      this->target_classification_sensors_[i].publish_state_unknown();
    }
  }
#endif
}

#ifdef USE_TEXT_SENSOR
void FP2Component::publish_postures_() {
  for (uint8_t i = 0; i < MAX_TARGETS; i++) {
    text_sensor::TextSensor *sens = this->target_posture_text_sensors_[i];
    if (sens == nullptr) {
      continue;
    }
    const char *posture = "none";  // no target, or not known
    if (i < this->target_records_) {
      if (this->targets_[i].posture == POSTURE_SITTING) {
        posture = "sitting";
      } else if (this->targets_[i].posture == POSTURE_STANDING) {
        posture = "standing";
      }
    }
    if (!sens->has_state() || sens->state != posture) {
      sens->publish_state(posture);
    }
  }
}
#endif

void FP2Component::handle_movement_(uint8_t value) {
  const char *event_type = value < std::size(MOVEMENT_EVENT_TYPES) ? MOVEMENT_EVENT_TYPES[value] : nullptr;
  if (event_type == nullptr) {
    ESP_LOGD(TAG, "Unknown movement event %u", value);
    return;
  }
#ifdef USE_EVENT
  if (this->movement_event_ != nullptr) {
    this->movement_event_->trigger(event_type);
  }
#endif
#ifdef USE_BINARY_SENSOR
  this->set_motion_(this->motion_binary_sensor_, this->motion_timer_, value != MOVEMENT_LEAVE);
#endif
}

#ifdef USE_BINARY_SENSOR
void FP2Component::set_motion_(binary_sensor::BinarySensor *sens, MotionTimer &timer, bool detected) {
  timer.active = detected;
  timer.last_event_ms = App.get_loop_component_start_time();
  PUBLISH_STATE(sens, detected);
}

void FP2Component::expire_motion_(uint32_t now) {
  if (this->motion_timeout_ms_ == 0) {
    return;
  }
  auto expire = [this, now](binary_sensor::BinarySensor *sens, MotionTimer &timer) {
    if (timer.active && now - timer.last_event_ms >= this->motion_timeout_ms_) {
      this->set_motion_(sens, timer, false);
    }
  };
  expire(this->motion_binary_sensor_, this->motion_timer_);
  for (auto &zone : this->zones_) {
    expire(zone.motion, zone.motion_timer);
  }
}
#endif

void FP2Component::handle_radar_query_(AttrId attr_id) {
  // Answered like the stock firmware: the orientation as UINT8, the tilt angle as UINT16.
  switch (attr_id) {
    case AttrId::ATTR_ID_DEVICE_DIRECTION: {
      uint8_t orientation = ORIENTATION_UP;
#ifdef USE_AQARA_FP2_ACCEL
      if (this->accel_ != nullptr) {
        orientation = static_cast<uint8_t>(this->accel_->get_orientation());
      }
#endif
      ESP_LOGD(TAG, "Radar asked for the orientation, answering %u", orientation);
      this->send_reply_(OpCode::OP_CODE_READ, attr_id, DataType::DATA_TYPE_UINT8, &orientation, 1);
      return;
    }
    case AttrId::ATTR_ID_ANGLE_SENSOR_DATA: {
      uint8_t angle = 0;
#ifdef USE_AQARA_FP2_ACCEL
      if (this->accel_ != nullptr) {
        angle = this->accel_->get_output_angle_z();
      }
#endif
      ESP_LOGD(TAG, "Radar asked for the tilt angle, answering %u", angle);
      this->check_radar_restart_();
      const uint8_t value[2] = {0, angle};
      this->send_reply_(OpCode::OP_CODE_READ, attr_id, DataType::DATA_TYPE_UINT16, value, sizeof(value));
      return;
    }
    default:
      ESP_LOGD(TAG, "Unhandled radar query 0x%04X", static_cast<uint16_t>(attr_id));
      return;
  }
}

void FP2Component::set_location_reporting_enabled(bool enabled) {
  this->location_reporting_active_ = enabled;
  // While waiting for a heartbeat the state is sent with the configuration.
  if (this->config_state_ != ConfigState::CONFIG_STATE_WAIT_HEARTBEAT) {
    const uint8_t value = enabled ? 1 : 0;
    if (!this->enqueue_write_(AttrId::ATTR_ID_LOCATION_REPORT_ENABLE, DataType::DATA_TYPE_UINT8, &value, 1)) {
      this->revert_location_reporting_();
      return;
    }
  }
  if (!enabled) {
    this->publish_location_unknown_();
  }
}

static const LogString *mode_name(RadarMode mode) {
  switch (mode) {
    case RadarMode::RADAR_MODE_FALL_DETECTION:
      return LOG_STR("fall detection");
    case RadarMode::RADAR_MODE_SLEEP:
      return LOG_STR("sleep");
    default:
      return LOG_STR("zone detection");
  }
}

#ifdef USE_NUMBER
static void log_numbers(const ZoneNumbers &numbers) {
  LOG_NUMBER("    ", "X1", numbers.x1);
  LOG_NUMBER("    ", "Y1", numbers.y1);
  LOG_NUMBER("    ", "X2", numbers.x2);
  LOG_NUMBER("    ", "Y2", numbers.y2);
}
#endif

#ifdef USE_EVENT
static void log_event(const char *prefix, const event::Event *evt) {
  if (evt != nullptr) {
    ESP_LOGCONFIG(TAG, "%sMovement event: '%s'", prefix, LOG_STR_ARG(evt->get_log_name()));
  }
}
#endif

void FP2Component::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Aqara FP2:\n"
                "  Mode: %s\n"
                "  Mounting position: %s\n"
                "  Left/right reverse: %s\n"
                "  Presence sensitivity: %s\n"
                "  Target update interval: %" PRIu32 " ms\n"
                "  Radar timeout: %" PRIu32 " ms\n"
                "  Motion timeout: %" PRIu32 " ms",
                LOG_STR_ARG(mode_name(this->mode_)),
                LOG_STR_ARG(MountingPositionStrings::get_log_str(this->mounting_position_, 0)),
                YESNO(this->left_right_reverse_),
                LOG_STR_ARG(SensitivityStrings::get_log_str(this->presence_sensitivity_, 0)), this->target_interval_ms_,
                this->radar_timeout_ms_, this->motion_timeout_ms_);
  LOG_PIN("  Reset pin: ", this->reset_pin_);
  for (size_t i = 0; i < this->zones_.size(); i++) {
    const FP2Zone &zone = this->zones_[i];
    ESP_LOGCONFIG(TAG, "  Zone %u: sensitivity %s", static_cast<unsigned>(i + 1),
                  LOG_STR_ARG(SensitivityStrings::get_log_str(zone.sensitivity, 0)));
#ifdef USE_BINARY_SENSOR
    LOG_BINARY_SENSOR("    ", "Presence", zone.presence);
    LOG_BINARY_SENSOR("    ", "Motion", zone.motion);
#endif
#ifdef USE_SELECT
    LOG_SELECT("    ", "Sensitivity", zone.sensitivity_select);
#endif
#ifdef USE_NUMBER
    log_numbers(zone.drawn.numbers);
#endif
#ifdef USE_EVENT
    log_event("    ", zone.movement);
#endif
  }
#ifdef USE_NUMBER
  for (const auto &grid : this->grids_) {
    log_numbers(grid.drawn.numbers);
  }
#endif
#ifdef USE_BINARY_SENSOR
  LOG_BINARY_SENSOR("  ", "Presence", this->presence_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Motion", this->motion_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Has target", this->target_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Fall", this->fall_binary_sensor_);
#endif
#ifdef USE_SENSOR
  LOG_SENSOR_WITH_DEDUP("  ", "Target count", this->target_count_sensor_);
  LOG_SENSOR_WITH_DEDUP("  ", "Radar temperature", this->radar_temperature_sensor_);
  LOG_SENSOR_WITH_DEDUP("  ", "Heart rate", this->heart_rate_sensor_);
  LOG_SENSOR_WITH_DEDUP("  ", "Breathing rate", this->breathing_rate_sensor_);
  for (uint8_t i = 0; i < MAX_TARGETS; i++) {
    LOG_SENSOR_WITH_DEDUP("  ", "Target X", this->target_x_sensors_[i]);
    LOG_SENSOR_WITH_DEDUP("  ", "Target Y", this->target_y_sensors_[i]);
    LOG_SENSOR_WITH_DEDUP("  ", "Target Z", this->target_z_sensors_[i]);
    LOG_SENSOR_WITH_DEDUP("  ", "Target speed", this->target_speed_sensors_[i]);
    LOG_SENSOR_WITH_DEDUP("  ", "Target classification", this->target_classification_sensors_[i]);
  }
#endif
#ifdef USE_TEXT_SENSOR
  LOG_TEXT_SENSOR("  ", "Radar version", this->radar_version_text_sensor_);
  LOG_TEXT_SENSOR("  ", "Sleep state", this->sleep_state_text_sensor_);
  for (auto *sens : this->target_posture_text_sensors_) {
    LOG_TEXT_SENSOR("  ", "Target posture", sens);
  }
#endif
#ifdef USE_EVENT
  log_event("  ", this->movement_event_);
#endif
#ifdef USE_SELECT
  LOG_SELECT("  ", "Presence sensitivity", this->presence_sensitivity_select_);
#endif
#ifdef USE_SWITCH
  LOG_SWITCH("  ", "Location report", this->location_report_switch_);
#endif
#ifdef USE_BUTTON
  LOG_BUTTON("  ", "Restart radar", this->restart_radar_button_);
  LOG_BUTTON("  ", "Reset presence", this->reset_presence_button_);
#endif
}

#ifdef USE_SELECT
// The select's options are low, medium and high, in the order of the radar's values 1-3.
static constexpr uint8_t SENSITIVITY_LOW = 1;
static constexpr uint8_t SENSITIVITY_HIGH = 3;

uint8_t SensitivitySelect::restore(uint8_t configured) {
  this->pref_ = this->make_entity_preference<uint8_t>();
  uint8_t sensitivity;
  if (!this->pref_.load(&sensitivity) || sensitivity < SENSITIVITY_LOW || sensitivity > SENSITIVITY_HIGH) {
    sensitivity = configured;
  }
  this->publish_state(static_cast<size_t>(sensitivity - SENSITIVITY_LOW));
  return sensitivity;
}

void SensitivitySelect::save(uint8_t sensitivity) {
  this->pref_.save(&sensitivity);
  this->publish_state(static_cast<size_t>(sensitivity - SENSITIVITY_LOW));
}

void SensitivitySelect::control(size_t index) {
  this->parent_->set_sensitivity(this->zone_id_, static_cast<uint8_t>(index + SENSITIVITY_LOW));
}
#endif

#ifdef USE_BUTTON
void RestartRadarButton::press_action() { this->parent_->restart_radar(); }

void ResetPresenceButton::press_action() { this->parent_->reset_presence(); }
#endif

#ifdef USE_SWITCH
void LocationReportSwitch::write_state(bool state) {
  // Published first: the parent publishes the old state again if the radar does not take it.
  this->publish_state(state);
  this->parent_->set_location_reporting_enabled(state);
}
#endif

}  // namespace esphome::aqara_fp2

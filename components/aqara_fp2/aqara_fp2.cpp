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
// Value bytes of a report shown in the debug log (enough for every non-blob report).
static constexpr size_t REPORT_LOG_BYTES = 8;

// Configuration steps, see build_config_command_().
static constexpr uint8_t ATTRIBUTE_STEPS = 15;
static constexpr uint8_t GRID_STEPS = 3;
static constexpr uint8_t ZONE_ACTIVATION_LIST_SIZE = 32;

// A changed zone is sent this long after its last change: the corners are set one by one.
static constexpr uint32_t ZONE_SETTLE_MS = 1000;

PROGMEM_STRING_TABLE(MountingPositionStrings, "unknown", "wall", "left corner", "right corner");
PROGMEM_STRING_TABLE(SensitivityStrings, "unknown", "low", "medium", "high");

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
  this->restore_zone_areas_();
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
#ifdef USE_SENSOR
  if (this->targets_pending_ && now - this->targets_published_ms_ >= this->target_interval_ms_) {
    this->publish_targets_(now);
  }
#endif
  this->process_commands_(now);
}

// --- Configuration -------------------------------------------------------------------------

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
  this->set_motion_(this->motion_binary_sensor_, this->motion_timer_, false);
  if (this->target_binary_sensor_ != nullptr && this->location_reporting_active_) {
    this->target_binary_sensor_->publish_state(false);
  }
#endif
  for (auto &zone : this->zones_) {
    zone.changed = false;
    zone.sending = true;
    this->reset_zone_state_(zone);
  }
}

// Sends the zones that changed since the configuration, as the stock firmware does when a zone is
// edited: the zone steps of the configuration, without a radar reset.
void FP2Component::start_zone_update_(uint32_t now) {
  bool changed = false;
  for (const auto &zone : this->zones_) {
    changed |= zone.changed;
  }
  if (!changed || now - this->zones_changed_ms_ < ZONE_SETTLE_MS) {
    return;
  }
  ESP_LOGD(TAG, "Sending changed zones");
  for (auto &zone : this->zones_) {
    zone.sending = zone.changed;
    zone.changed = false;
    if (zone.sending) {
      this->reset_zone_state_(zone);
    }
  }
  this->config_state_ = ConfigState::CONFIG_STATE_SENDING;
  this->config_step_ = ATTRIBUTE_STEPS + GRID_STEPS;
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

// Fills `cmd` with configuration step `step`. Returns false for a step that does not apply (an
// unconfigured grid), which is then skipped.
bool FP2Component::build_config_command_(uint8_t step, FP2Command &cmd) const {
  if (step < ATTRIBUTE_STEPS) {
    switch (step) {
      case 0:
        fill_uint8(cmd, AttrId::ATTR_ID_MONITOR_MODE, DataType::DATA_TYPE_UINT8, 0);
        break;
      case 1:
        fill_uint8(cmd, AttrId::ATTR_ID_LEFT_RIGHT_REVERSE, DataType::DATA_TYPE_UINT8,
                   this->left_right_reverse_ ? 2 : 0);
        break;
      case 2:
        fill_uint8(cmd, AttrId::ATTR_ID_PRESENCE_DETECT_SENSITIVITY, DataType::DATA_TYPE_UINT8,
                   this->presence_sensitivity_);
        break;
      case 3:
        fill_uint8(cmd, AttrId::ATTR_ID_CLOSING_SETTING, DataType::DATA_TYPE_UINT8, 1);
        break;
      case 4:
        fill_uint16(cmd, AttrId::ATTR_ID_ZONE_CLOSE_AWAY_ENABLE, 0x0001);
        break;
      case 5:
        fill_uint8(cmd, AttrId::ATTR_ID_PEOPLE_COUNT_REPORT_ENABLE, DataType::DATA_TYPE_BOOL, 1);
        break;
      case 6:
        fill_uint8(cmd, AttrId::ATTR_ID_PEOPLE_NUMBER_ENABLE, DataType::DATA_TYPE_BOOL, 1);
        break;
      case 7:
        fill_uint8(cmd, AttrId::ATTR_ID_TARGET_TYPE_ENABLE, DataType::DATA_TYPE_BOOL, 1);
        break;
      case 8:
        fill_uint8(cmd, AttrId::ATTR_ID_WALL_CORNER_POS, DataType::DATA_TYPE_UINT8, this->mounting_position_);
        break;
      case 9:
        fill_uint8(cmd, AttrId::ATTR_ID_DWELL_TIME_ENABLE, DataType::DATA_TYPE_UINT8, 0);
        break;
      case 10:
        fill_uint8(cmd, AttrId::ATTR_ID_WALK_DISTANCE_ENABLE, DataType::DATA_TYPE_UINT8, 0);
        break;
      // Steps 11 and 12 follow the stock firmware's start-up sequence; nothing here uses the
      // thermal reports they enable (larger ones are acknowledged without being processed).
      case 11:
        fill_uint8(cmd, AttrId::ATTR_ID_THERMO_EN, DataType::DATA_TYPE_BOOL, 1);
        break;
      case 12:
        fill_uint8(cmd, AttrId::ATTR_ID_THERMO_DATA, DataType::DATA_TYPE_UINT8, 1);
        break;
      case 13:
        fill_uint8(cmd, AttrId::ATTR_ID_LOCATION_REPORT_ENABLE, DataType::DATA_TYPE_UINT8,
                   this->location_reporting_active_ ? 1 : 0);
        break;
      // The radar sends no presence or motion reports until the work mode is written; the stock
      // firmware writes 3.
      default:
        fill_uint8(cmd, AttrId::ATTR_ID_WORK_MODE, DataType::DATA_TYPE_UINT8, 3);
        break;
    }
    return true;
  }
  step -= ATTRIBUTE_STEPS;

  if (step < GRID_STEPS) {
    if (step == 0 && this->has_interference_grid_) {
      fill_blob(cmd, AttrId::ATTR_ID_INTERFERENCE_MAP, this->interference_grid_.data(), GRID_SIZE);
      return true;
    }
    if (step == 1 && this->has_exit_grid_) {
      fill_blob(cmd, AttrId::ATTR_ID_ENTRY_EXIT_MAP, this->exit_grid_.data(), GRID_SIZE);
      return true;
    }
    if (step == 2 && this->has_edge_grid_) {
      fill_blob(cmd, AttrId::ATTR_ID_EDGE_MAP, this->edge_grid_.data(), GRID_SIZE);
      return true;
    }
    return false;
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
    if (this->inflight_.attr_id == AttrId::ATTR_ID_LOCATION_REPORT_ENABLE) {
      this->revert_location_reporting_();
    } else if (this->inflight_.attr_id == AttrId::ATTR_ID_PRESENCE_DETECT_SENSITIVITY) {
      this->revert_sensitivity_(0, this->inflight_.data[3]);
    } else if (this->inflight_.attr_id == AttrId::ATTR_ID_ZONE_SENSITIVITY) {
      this->revert_sensitivity_(this->inflight_.data[3], this->inflight_.data[4]);
    }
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

bool FP2Zone::is_empty() const {
  return std::all_of(this->grid.begin(), this->grid.end(), [](uint8_t cells) { return cells == 0; });
}

#ifdef USE_NUMBER
bool ZoneArea::is_valid() const { return std::max({this->x1, this->y1, this->x2, this->y2}) <= GRID_CELLS; }

GridMap ZoneArea::to_grid() const {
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
  return grid;
}

ZoneArea ZoneArea::from_grid(const GridMap &grid) {
  ZoneArea area{};
  for (uint8_t y = 1; y <= GRID_CELLS; y++) {
    const uint16_t columns = encode_uint16(grid[(y - 1) * 2], grid[(y - 1) * 2 + 1]);
    for (uint8_t x = 1; x <= GRID_CELLS; x++) {
      if ((columns & (1U << (16 - GRID_COL_OFFSET - x))) == 0) {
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

// A stored area replaces the configured grid.
void FP2Component::restore_zone_areas_() {
  for (auto &zone : this->zones_) {
    const ZoneNumbers &numbers = zone.numbers;
    if (numbers.x1 == nullptr) {
      continue;
    }
    zone.area_pref = numbers.x1->make_entity_preference<ZoneArea>();
    ZoneArea stored;
    if (zone.area_pref.load(&stored) && stored.is_valid()) {
      zone.area = stored;
      zone.grid = stored.to_grid();
    } else {
      zone.area = ZoneArea::from_grid(zone.grid);
    }
    numbers.x1->publish_state(zone.area.x1);
    numbers.y1->publish_state(zone.area.y1);
    numbers.x2->publish_state(zone.area.x2);
    numbers.y2->publish_state(zone.area.y2);
  }
}

void FP2Component::update_zone_area(uint8_t zone) {
  FP2Zone &target = this->zones_[zone];
  auto cell = [](const number::Number *corner) { return static_cast<uint8_t>(std::lround(corner->state)); };
  const ZoneArea area{cell(target.numbers.x1), cell(target.numbers.y1), cell(target.numbers.x2),
                      cell(target.numbers.y2)};
  if (area == target.area) {
    return;
  }
  target.area = area;
  target.area_pref.save(&area);
  const GridMap grid = area.to_grid();
  if (grid == target.grid) {
    return;  // still incomplete
  }
  target.grid = grid;
  // While waiting for a heartbeat it is sent with the configuration.
  if (this->config_state_ != ConfigState::CONFIG_STATE_WAIT_HEARTBEAT) {
    target.changed = true;
    this->zones_changed_ms_ = App.get_loop_component_start_time();
  }
}
#endif

// --- Radar watchdog ------------------------------------------------------------------------

void FP2Component::restart_radar() {
  ESP_LOGI(TAG, "Restarting radar");
  this->reset_pending_ = false;
  this->forget_radar_state_();
  this->rx_state_ = RxState::RX_STATE_SYNC;
  this->last_rx_ms_ = App.get_loop_component_start_time();
  this->radar_lost_ = false;
  this->perform_reset_();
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
  for (auto *sens : {this->presence_binary_sensor_, this->motion_binary_sensor_}) {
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
  this->publish_location_unknown_();
}

void FP2Component::publish_location_unknown_() {
#ifdef USE_SENSOR
  this->targets_pending_ = false;
  for (uint8_t i = 0; i < MAX_TARGETS; i++) {
    this->target_x_sensors_[i].publish_state_unknown();
    this->target_y_sensors_[i].publish_state_unknown();
    this->target_z_sensors_[i].publish_state_unknown();
    this->target_speed_sensors_[i].publish_state_unknown();
  }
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
        this->inflight_active_ = false;
        if (attr_id == AttrId::ATTR_ID_LOCATION_REPORT_ENABLE) {
          this->location_reporting_confirmed_ = this->inflight_.data[3] != 0;
        } else if (attr_id == AttrId::ATTR_ID_PRESENCE_DETECT_SENSITIVITY) {
          this->confirmed_sensitivity_(0) = this->inflight_.data[3];
        } else if (attr_id == AttrId::ATTR_ID_ZONE_SENSITIVITY) {
          this->confirmed_sensitivity_(this->inflight_.data[3]) = this->inflight_.data[4];
        }
        if (!this->inflight_is_config_ && this->config_state_ == ConfigState::CONFIG_STATE_DONE) {
          this->status_clear_warning();
        }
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
    // A heartbeat from before the boot reset is ignored: the reset would cut the configuration off.
    if (this->config_state_ == ConfigState::CONFIG_STATE_WAIT_HEARTBEAT && !this->reset_pending_) {
      this->start_configuration_();
    }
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
    case AttrId::ATTR_ID_ZONE_PRESENCE:
    case AttrId::ATTR_ID_DETECT_ZONE_MOTION: {
      // Payload: [attr 2][type 0x01][zone id][state]. Zone motion states are event flags that are
      // not decoded yet: any of them counts as motion.
      if (len < 5 || payload[2] != 0x01 || payload[3] == 0 || payload[3] > this->zones_.size()) {
        return;
      }
      FP2Zone &zone = this->zones_[payload[3] - 1];
      if (zone.is_empty()) {
        return;
      }
      const bool state = payload[4] != 0;
      if (attr_id == AttrId::ATTR_ID_DETECT_ZONE_MOTION) {
        this->set_motion_(zone.motion, zone.motion_timer, state);
        return;
      }
      PUBLISH_STATE(zone.presence, state);
      if (!state) {
        this->set_motion_(zone.motion, zone.motion_timer, false);
      }
      return;
    }
#endif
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

#ifdef USE_SENSOR
  uint8_t records = 0;
  for (uint16_t offset = 6; records < count && offset + TARGET_RECORD_LEN <= this->rx_len_;
       offset += TARGET_RECORD_LEN) {
    // Record layout: id(1) x(2) y(2) z(2) velocity(2) snr(2) classifier(1) posture(1) active(1).
    const uint8_t *record = payload + offset;
    this->targets_[records++] = {static_cast<int16_t>(encode_uint16(record[1], record[2])),
                                 static_cast<int16_t>(encode_uint16(record[3], record[4])),
                                 static_cast<int16_t>(encode_uint16(record[5], record[6])),
                                 static_cast<int16_t>(encode_uint16(record[7], record[8]))};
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
  this->target_count_sensor_.publish_state_if_not_dup(count);
#endif
#ifdef USE_BINARY_SENSOR
  PUBLISH_STATE(this->target_binary_sensor_, count > 0);
#endif
}

#ifdef USE_SENSOR
void FP2Component::publish_targets_(uint32_t now) {
  this->targets_pending_ = false;
  this->targets_published_ms_ = now;
  for (uint8_t i = 0; i < MAX_TARGETS; i++) {
    if (i < this->target_records_) {
      const TargetPosition &target = this->targets_[i];
      this->target_x_sensors_[i].publish_state_if_not_dup(target.x);
      this->target_y_sensors_[i].publish_state_if_not_dup(target.y);
      this->target_z_sensors_[i].publish_state_if_not_dup(target.z);
      this->target_speed_sensors_[i].publish_state_if_not_dup(target.speed);
    } else {
      this->target_x_sensors_[i].publish_state_unknown();
      this->target_y_sensors_[i].publish_state_unknown();
      this->target_z_sensors_[i].publish_state_unknown();
      this->target_speed_sensors_[i].publish_state_unknown();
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

void FP2Component::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Aqara FP2:\n"
                "  Mounting position: %s\n"
                "  Left/right reverse: %s\n"
                "  Presence sensitivity: %s\n"
                "  Target update interval: %" PRIu32 " ms\n"
                "  Radar timeout: %" PRIu32 " ms\n"
                "  Motion timeout: %" PRIu32 " ms",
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
    LOG_NUMBER("    ", "X1", zone.numbers.x1);
    LOG_NUMBER("    ", "Y1", zone.numbers.y1);
    LOG_NUMBER("    ", "X2", zone.numbers.x2);
    LOG_NUMBER("    ", "Y2", zone.numbers.y2);
#endif
  }
#ifdef USE_BINARY_SENSOR
  LOG_BINARY_SENSOR("  ", "Presence", this->presence_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Motion", this->motion_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Has target", this->target_binary_sensor_);
#endif
#ifdef USE_SENSOR
  LOG_SENSOR_WITH_DEDUP("  ", "Target count", this->target_count_sensor_);
  LOG_SENSOR_WITH_DEDUP("  ", "Radar temperature", this->radar_temperature_sensor_);
  for (uint8_t i = 0; i < MAX_TARGETS; i++) {
    LOG_SENSOR_WITH_DEDUP("  ", "Target X", this->target_x_sensors_[i]);
    LOG_SENSOR_WITH_DEDUP("  ", "Target Y", this->target_y_sensors_[i]);
    LOG_SENSOR_WITH_DEDUP("  ", "Target Z", this->target_z_sensors_[i]);
    LOG_SENSOR_WITH_DEDUP("  ", "Target speed", this->target_speed_sensors_[i]);
  }
#endif
#ifdef USE_TEXT_SENSOR
  LOG_TEXT_SENSOR("  ", "Radar version", this->radar_version_text_sensor_);
#endif
#ifdef USE_EVENT
  if (this->movement_event_ != nullptr) {
    ESP_LOGCONFIG(TAG, "  Movement event: '%s'", LOG_STR_ARG(this->movement_event_->get_log_name()));
  }
#endif
#ifdef USE_SELECT
  LOG_SELECT("  ", "Presence sensitivity", this->presence_sensitivity_select_);
#endif
#ifdef USE_SWITCH
  LOG_SWITCH("  ", "Location report", this->location_report_switch_);
#endif
#ifdef USE_BUTTON
  LOG_BUTTON("  ", "Restart radar", this->restart_radar_button_);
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
#endif

#ifdef USE_SWITCH
void LocationReportSwitch::write_state(bool state) {
  // Published first: the parent publishes the old state again if the radar does not take it.
  this->publish_state(state);
  this->parent_->set_location_reporting_enabled(state);
}
#endif

}  // namespace esphome::aqara_fp2

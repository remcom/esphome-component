#include "thermia_itec_eco.h"

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#ifdef USE_THERMIA_ITEC_ECO_API_INPUT
#include "esphome/components/api/api_server.h"
#endif

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstring>
#include <utility>

namespace esphome::thermia_itec_eco {

ESPHOME_LOG_TAG(TAG, "thermia_itec_eco");

// Slaves on the bus. The display panel is the only master.
static constexpr uint8_t SLAVE_CONTROLLER = 0x02;    // indoor I/O board: temperatures, outputs
static constexpr uint8_t SLAVE_ROOM_SENSOR = 0x0A;   // accessory slot: Modbus room sensor (086U9563)
static constexpr uint8_t SLAVE_SETTINGS = 0x0F;      // settings pages published by the display
static constexpr uint8_t SLAVE_OUTDOOR_UNIT = 0x1E;  // outdoor unit (via the COMM KIT)

static constexpr uint8_t FUNCTION_READ_HOLDING = 0x03;
static constexpr uint8_t FUNCTION_READ_INPUT = 0x04;
static constexpr uint8_t FUNCTION_WRITE_MULTIPLE = 0x10;
static constexpr uint8_t FUNCTION_READ_WRITE_MULTIPLE = 0x17;
static constexpr uint8_t FUNCTION_EXCEPTION = 0x80;

// Controller (0x02), read by the display: whole °C, NOT_CONNECTED for an absent probe.
static constexpr uint16_t REG_SUPPLY_TEMPERATURE = 0xA7F8;
static constexpr uint16_t REG_HOT_WATER_TOP_TEMPERATURE = 0xA7FB;
static constexpr uint16_t REG_HOT_WATER_TEMPERATURE = 0xA7FC;
static constexpr uint16_t REG_OUTDOOR_TEMPERATURE = 0xA802;
static constexpr int16_t NOT_CONNECTED = -1000;
// Controller (0x02), written by the display: outputs (mapped with the display's manual test).
static constexpr uint16_t REG_OUTPUTS = 0xA80C;
static constexpr uint16_t OUTPUT_HOT_WATER_VALVE = 1 << 0;
static constexpr uint16_t OUTPUT_EXTERNAL_AUX_HEATER = 1 << 3;
static constexpr uint16_t OUTPUT_IMMERSION_HEATER_1 = 1 << 7;
static constexpr uint16_t REG_OUTPUTS_2 = 0xA80D;
static constexpr uint16_t OUTPUT_2_IMMERSION_HEATER_2 = 1 << 4;
static constexpr uint16_t REG_CIRCULATION_PUMP_SPEED = 0xA80F;  // %, 5 = stopped

// Outdoor unit (0x1E), read by the display (FC04): tenths unless noted.
static constexpr uint16_t REG_CONDENSER_INLET = 0x0000;
static constexpr uint16_t REG_CONDENSER_OUTLET = 0x0001;
// 0x0002-0x0006 and 0x000A: unconfirmed on the Eco. Names from ryckema/Thermia_itec (iTec Eco
// profile, "candidate"); liquid line and evaporator are inferred from iTec Eco 5 captures
// (0x0002 tracks the condenser water, 0x0004 drops below the outdoor air while running).
static constexpr uint16_t REG_LIQUID_LINE = 0x0002;
static constexpr uint16_t REG_DISCHARGE_GAS = 0x0003;
static constexpr uint16_t REG_EVAPORATOR = 0x0004;
static constexpr uint16_t REG_OUTDOOR_UNIT_AIR = 0x0005;
static constexpr uint16_t REG_COMPRESSOR_TEMPERATURE = 0x0006;
static constexpr uint16_t REG_OUTDOOR_UNIT_TARGET = 0x000A;       // 0.1 °C
static constexpr uint16_t REG_HIGH_PRESSURE = 0x0008;             // 0.1 bar
static constexpr uint16_t REG_COMPRESSOR_FREQUENCY = 0x000B;      // Hz
static constexpr uint16_t REG_COMPRESSOR_CURRENT = 0x000D;        // 0.1 A
static constexpr uint16_t REG_OUTDOOR_FAN_SPEED = 0x000E;         // rpm
static constexpr uint16_t REG_EXPANSION_VALVE_POSITION = 0x0010;  // steps
static constexpr uint16_t NOT_AVAILABLE = 0xFFFF;
static constexpr uint16_t REG_UNIT_STATE = 0x0014;
static constexpr uint16_t UNIT_STATE_COMPRESSOR = 1 << 0;
static constexpr uint16_t UNIT_STATE_OUTDOOR_FAN = 1 << 2;
static constexpr uint16_t UNIT_STATE_CIRCULATION_PUMP = 1 << 3;
static constexpr uint16_t REG_UNIT_STATUS = 0x0015;
static constexpr uint16_t UNIT_STATUS_DEFROST = 1 << 2;
// Outdoor unit (0x1E), written by the display (FC16).
static constexpr uint16_t REG_TARGET_SUPPLY_TEMPERATURE = 0x0001;  // 0.1 °C
static constexpr uint16_t REG_MODE_REQUEST = 0x0004;               // 1 heating, 2 hot water, 3 cooling
static constexpr uint16_t MODE_HEATING = 1;
static constexpr uint16_t MODE_HOT_WATER = 2;
static constexpr uint16_t MODE_COOLING = 3;

// Room sensor slot (0x0A): the display reads three words and writes three in one FC23 poll.
static constexpr uint16_t REG_ROOM_TEMPERATURE = 0xB3B0;    // 0.1 °C, from the sensor
static constexpr uint16_t ROOM_SENSOR_READ_COUNT = 3;       // temperature, setpoint request, top-up request
static constexpr uint16_t REG_ROOM_OUTDOOR = 0xB3C4;        // pushed by the display (unused here)
static constexpr uint16_t REG_ROOM_SETPOINT = 0xB3C5;       // °C, the controller's room setpoint
static constexpr uint16_t REG_ROOM_TOP_UP_STATUS = 0xB3C6;  // 2 while a hot water top-up runs
static constexpr uint16_t ROOM_TOP_UP_ACTIVE = 2;

// Settings (0x0F), written by the display: the HEATING menu page at 1000.
static constexpr uint16_t REG_HEATING_CURVE = 1000;
static constexpr uint16_t REG_HEATING_CURVE_MIN = 1001;
static constexpr uint16_t REG_HEATING_CURVE_MAX = 1002;
static constexpr uint16_t REG_CURVE_CORRECTION_PLUS_5 = 1003;
static constexpr uint16_t REG_CURVE_CORRECTION_0 = 1004;
static constexpr uint16_t REG_CURVE_CORRECTION_MINUS_5 = 1005;
static constexpr uint16_t REG_HEATING_STOP_TEMPERATURE = 1006;
static constexpr uint16_t REG_SETBACK_TEMPERATURE = 1007;
static constexpr uint16_t REG_ROOM_FACTOR = 1008;
static constexpr uint16_t REG_HIGH_POWER = 1011;

// A partial frame that has not grown for this long is noise: resynchronise.
static constexpr uint32_t RX_STALE_MS = 50;
// Modbus RTU frame gap at 9600 baud, 11 bits per character: 3.5 characters ≈ 4 ms.
static constexpr uint32_t FRAME_GAP_US = 4100;
#ifdef USE_SENSOR
// Flash writes while the compressor runs; starts, stops and defrosts are stored at once.
static constexpr uint32_t COUNTER_SAVE_S = 3600;
#endif
#ifdef USE_THERMIA_ITEC_ECO_HEAT_ESTIMATE
static constexpr uint8_t HEAT_SAMPLES = 6;             // per update interval
static constexpr float PUMP_STOPPED = 5.0f;            // %
static constexpr float WATER_HEAT_CAPACITY = 1160.0f;  // W per m³/h per K
static constexpr float MIN_COP_POWER = 100.0f;         // W, below this the compressor is not running steadily
static constexpr float MAX_COP = 10.0f;                // implausible above
// A COP over less electricity than this says nothing.
static constexpr uint32_t MIN_COP_WH = 100;
static constexpr uint32_t ENERGY_SAVE_MS = 3600000;
#endif
#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
// The display polls the room sensor about every 4 s; without a reply for this long it is not active.
static constexpr uint32_t ROOM_SENSOR_ACTIVE_MS = 15000;
// Time for the first room temperature after boot, before its absence is a warning.
static constexpr uint32_t ROOM_INPUT_GRACE_MS = 60000;
// A request that could not be sent for this long is dropped, not carried out hours later.
static constexpr uint32_t REQUEST_TIMEOUT_MS = 60000;
// A setpoint request the controller has not adopted after this many replies is dropped.
static constexpr uint8_t MAX_SETPOINT_REPLIES = 5;
// The display waits about 145 ms for the reply. A poll that may be older than this gets none: a late
// reply would collide with the display's next request.
static constexpr uint32_t REPLY_WINDOW_MS = 100;
// Accepted room temperature input, °C.
static constexpr float MIN_ROOM_TEMPERATURE = 0.0f;
static constexpr float MAX_ROOM_TEMPERATURE = 40.0f;
// Room setpoints the display accepts, °C.
static constexpr uint16_t MIN_ROOM_SETPOINT = 10;
static constexpr uint16_t MAX_ROOM_SETPOINT = 30;
#endif

// Modbus registers are big-endian (encode_value / put_be16); the CRC is sent low byte first.
static bool crc_ok(const uint8_t *frame, size_t len) {
  return crc16(frame, len - 2) == encode_value_le<uint16_t>(frame + len - 2);
}

bool RegisterBlock::get(uint16_t address, uint16_t &value) const {
  if (address < this->start || address - this->start >= this->count)
    return false;
  value = encode_value<uint16_t>(this->data + 2 * (address - this->start));
  return true;
}

#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
#ifdef USE_NUMBER
void RoomSetpointNumber::control(float value) { this->parent_->request_room_setpoint(value); }
#endif

#ifdef USE_BUTTON
void HotWaterTopUpButton::press_action() { this->parent_->request_hot_water_top_up(); }
#endif

#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
climate::ClimateTraits HeatPumpClimate::traits() {
  auto traits = climate::ClimateTraits();
  traits.add_feature_flags(climate::CLIMATE_SUPPORTS_CURRENT_TEMPERATURE | climate::CLIMATE_SUPPORTS_ACTION);
  // The operating mode can only be changed on the display
  traits.set_supported_modes({climate::CLIMATE_MODE_HEAT});
  traits.set_visual_min_temperature(MIN_ROOM_SETPOINT);
  traits.set_visual_max_temperature(MAX_ROOM_SETPOINT);
  traits.set_visual_target_temperature_step(1.0f);
  traits.set_visual_current_temperature_step(0.1f);
  return traits;
}

void HeatPumpClimate::control(const climate::ClimateCall &call) {
  if (const auto &setpoint = call.get_target_temperature())
    this->parent_->request_room_setpoint(*setpoint);
  // Also when nothing changed, so a refused setpoint does not stay on the screen
  this->publish_state();
}
#endif

#ifdef USE_SWITCH
void RoomSensorSwitch::write_state(bool state) {
  this->parent_->set_room_sensor_enabled(state);
  this->publish_state(state);
}
#endif
#endif

void ThermiaItecEco::setup() {
  this->last_frame_ms_ = millis();
  if (this->bus_timeout_ms_ > 0)
    this->set_interval(1000, [this]() { this->check_bus_timeout_(); });

#ifdef USE_SENSOR
  if (this->has_counters_()) {
    this->counters_pref_ = global_preferences->make_preference<Counters>(fnv1_hash("thermia_itec_eco_counters"), true);
    if (!this->counters_pref_.load(&this->counters_))
      this->counters_ = {};
    this->saved_run_s_ = this->counters_.compressor_run_s;
    this->publish_counters_();
  }
#endif
#ifdef USE_THERMIA_ITEC_ECO_HEAT_ESTIMATE
  if (this->has_energy_()) {
    this->energy_pref_ = global_preferences->make_preference<Energy>(fnv1_hash("thermia_itec_eco_energy"), true);
    if (!this->energy_pref_.load(&this->energy_))
      this->energy_ = {};
    this->publish_energy_();
  }
  this->set_interval(this->heat_interval_ms_ / HEAT_SAMPLES, [this]() { this->sample_heat_(); });
#endif

#ifdef USE_THERMIA_ITEC_ECO_SHORT_CYCLING
  this->publish_binary_sensor_(BINARY_SENSOR_TYPE_SHORT_CYCLING, false);
  this->set_interval(1000, [this]() { this->check_short_cycling_(); });
#endif
#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
  this->climate_->mode = climate::CLIMATE_MODE_HEAT;
  this->update_climate_();
#endif

#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
  this->setup_ms_ = millis();
  this->set_interval(1000, [this]() { this->check_room_sensor_(); });
  this->room_temperature_input_->add_on_state_callback([this](float value) {
    if (!std::isnan(value)) {
      this->room_input_ms_ = millis();
      this->room_input_seen_ = true;
    }
  });
#ifdef USE_SWITCH
  // Through write_state(): enables the emulation and publishes; off when nothing is restored
  if (this->room_sensor_switch_ != nullptr)
    this->room_sensor_switch_->restore(false);
#endif
#endif
}

void ThermiaItecEco::loop() {
  this->read_bus_();
  this->parse_buffer_();

#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
  if (this->reply_due_) {
    this->reply_due_ = false;
    // Anything after the poll means the bus has moved on (or another sensor is answering).
    if (this->rx_len_ == 0 && this->available() == 0) {
      const uint32_t age = millis() - this->oldest_rx_ms_;
      if (age <= REPLY_WINDOW_MS) {
        this->send_room_sensor_reply_();
      } else {
        ESP_LOGD(TAG, "Main loop held up for %" PRIu32 " ms: not answering the room sensor poll", age);
      }
    }
  }
#endif
}

void ThermiaItecEco::read_bus_() {
  const uint32_t now = App.get_loop_component_start_time();
#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
  const uint32_t previous_check = this->last_check_ms_;
  this->last_check_ms_ = millis();
#endif
  size_t available = this->available();
  if (available == 0) {
    // A partial frame that stopped growing is noise: skip one byte and look for the next frame.
    if (this->rx_len_ > 0 && now - this->last_rx_ms_ > RX_STALE_MS) {
      std::memmove(this->rx_buffer_.data(), this->rx_buffer_.data() + 1, this->rx_len_ - 1);
      this->rx_len_--;
      this->last_rx_ms_ = now;
    }
    return;
  }
  while (available > 0) {
    if (this->rx_len_ == this->rx_buffer_.size()) {
      // Full without a frame: drop the older half (parse_buffer_() keeps at most one partial frame).
      std::memmove(this->rx_buffer_.data(), this->rx_buffer_.data() + MAX_FRAME, this->rx_len_ - MAX_FRAME);
      this->rx_len_ -= MAX_FRAME;
    }
    size_t chunk = std::min(available, this->rx_buffer_.size() - this->rx_len_);
    if (!this->read_array(this->rx_buffer_.data() + this->rx_len_, chunk))
      break;
    this->rx_len_ += chunk;
    available -= chunk;
    this->parse_buffer_();
  }
  this->last_rx_ms_ = now;
  this->last_rx_us_ = micros();
#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
  this->oldest_rx_ms_ = previous_check;
#endif
}

size_t ThermiaItecEco::match_frame(const uint8_t *data, size_t available, bool &incomplete) {
  incomplete = false;
  if (available < 2)
    return 0;
  const uint8_t function = data[1];

  // The frame length follows from the function code; requests and replies differ, so try both.
  std::array<size_t, 2> candidates{};
  size_t count = 0;
  bool need_more = false;
  switch (function) {
    case FUNCTION_READ_HOLDING:
    case FUNCTION_READ_INPUT:
      candidates[count++] = 8;  // request
      if (available > 2) {
        candidates[count++] = 5 + data[2];  // reply
      } else {
        need_more = true;
      }
      break;
    case FUNCTION_WRITE_MULTIPLE:
      candidates[count++] = 8;  // reply
      if (available > 6) {
        candidates[count++] = 9 + data[6];  // request
      } else {
        need_more = true;
      }
      break;
    case FUNCTION_READ_WRITE_MULTIPLE:
      if (available > 2) {
        candidates[count++] = 5 + data[2];  // reply
      } else {
        need_more = true;
      }
      if (available > 10) {
        candidates[count++] = 13 + data[10];  // request
      } else {
        need_more = true;
      }
      break;
    default:
      if ((function & FUNCTION_EXCEPTION) == 0)
        return 0;
      candidates[count++] = 5;
      break;
  }
  if (count == 2 && candidates[1] < candidates[0])
    std::swap(candidates[0], candidates[1]);

  for (size_t i = 0; i < count; i++) {
    const size_t len = candidates[i];
    if (len > MAX_FRAME)
      continue;
    if (len > available) {
      need_more = true;
      continue;
    }
    if (crc_ok(data, len))
      return len;
  }
  incomplete = need_more;
  return 0;
}

void ThermiaItecEco::parse_buffer_() {
  size_t pos = 0;
  while (pos < this->rx_len_) {
    bool incomplete;
    const size_t len = match_frame(this->rx_buffer_.data() + pos, this->rx_len_ - pos, incomplete);
    if (len > 0) {
      this->handle_frame_(this->rx_buffer_.data() + pos, len);
      pos += len;
    } else if (incomplete) {
      break;
    } else {
      pos++;
    }
  }
  if (pos > 0) {
    std::memmove(this->rx_buffer_.data(), this->rx_buffer_.data() + pos, this->rx_len_ - pos);
    this->rx_len_ -= pos;
  }
}

void ThermiaItecEco::handle_frame_(const uint8_t *frame, size_t len) {
  this->last_frame_ms_ = App.get_loop_component_start_time();
  if (this->bus_lost_) {
    this->bus_lost_ = false;
    ESP_LOGI(TAG, "Receiving heat pump data again");
    this->update_warning_();
  }

#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
  if (this->echo_expected_) {
    this->echo_expected_ = false;
    // Our own reply, echoed by the transceiver.
    if (len == this->last_reply_.size() && std::memcmp(frame, this->last_reply_.data(), len) == 0)
      return;
  }
#endif

  const uint8_t slave = frame[0];
  const uint8_t function = frame[1];
  ESP_LOGVV(TAG, "Frame from/to 0x%02X, function 0x%02X, %u bytes", slave, function, static_cast<unsigned>(len));

  if ((function & FUNCTION_EXCEPTION) != 0) {
    this->request_pending_ = false;
    return;
  }

  // A slave's reply to the display's last request. Replies carry no register address.
  const bool reads =
      function == FUNCTION_READ_HOLDING || function == FUNCTION_READ_INPUT || function == FUNCTION_READ_WRITE_MULTIPLE;
  if (reads && this->request_pending_ && this->request_.slave == slave && this->request_.function == function &&
      len == 5 + 2 * static_cast<size_t>(this->request_.count) && frame[2] == 2 * this->request_.count) {
    this->request_pending_ = false;
#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
    if (slave == SLAVE_ROOM_SENSOR && function == FUNCTION_READ_WRITE_MULTIPLE)
      this->on_room_sensor_peer_();
#endif
    this->handle_read_(slave, RegisterBlock{this->request_.start, this->request_.count, frame + 3});
    return;
  }

  switch (function) {
    case FUNCTION_READ_HOLDING:
    case FUNCTION_READ_INPUT:
      if (len == 8) {
        this->request_ = Request{slave, function, encode_value<uint16_t>(frame + 2), encode_value<uint16_t>(frame + 4)};
        this->request_pending_ = true;
      }
      return;
    case FUNCTION_WRITE_MULTIPLE: {
      this->request_pending_ = false;
      const uint16_t count = encode_value<uint16_t>(frame + 4);
      if (len == 9 + static_cast<size_t>(frame[6]) && frame[6] == 2 * count)
        this->handle_write_(slave, RegisterBlock{encode_value<uint16_t>(frame + 2), count, frame + 7});
      return;
    }
    case FUNCTION_READ_WRITE_MULTIPLE: {
      const uint16_t write_count = encode_value<uint16_t>(frame + 8);
      if (len < 13 || len != 13 + static_cast<size_t>(frame[10]) || frame[10] != 2 * write_count)
        return;
      const uint16_t read_start = encode_value<uint16_t>(frame + 2);
      const uint16_t read_count = encode_value<uint16_t>(frame + 4);
      this->request_ = Request{slave, function, read_start, read_count};
      this->request_pending_ = true;
      this->handle_write_(slave, RegisterBlock{encode_value<uint16_t>(frame + 6), write_count, frame + 11});
#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
      if (slave == SLAVE_ROOM_SENSOR && read_start == REG_ROOM_TEMPERATURE && read_count == ROOM_SENSOR_READ_COUNT)
        this->on_room_sensor_poll_();
#endif
      return;
    }
    default:
      return;
  }
}

void ThermiaItecEco::handle_read_(uint8_t slave, const RegisterBlock &block) {
  uint16_t value;
#ifdef USE_SENSOR
  // Temperatures in whole °C (controller) or tenths (outdoor unit, room sensor), signed.
  auto whole = [&](uint16_t address, SensorType type) {
    if (block.get(address, value)) {
      const auto temperature = static_cast<int16_t>(value);
      this->publish_sensor_(type, temperature == NOT_CONNECTED ? NAN : static_cast<float>(temperature));
    }
  };
  auto tenths = [&](uint16_t address, SensorType type) {
    if (block.get(address, value))
      this->publish_sensor_(type, static_cast<int16_t>(value) / 10.0f);
  };
  // Unsigned values, NOT_AVAILABLE when the outdoor unit has none (high pressure while idle).
  auto scaled = [&](uint16_t address, SensorType type, float scale) {
    if (block.get(address, value))
      this->publish_sensor_(type, value == NOT_AVAILABLE ? NAN : value * scale);
  };
#endif

  switch (slave) {
    case SLAVE_CONTROLLER:
#ifdef USE_SENSOR
      whole(REG_SUPPLY_TEMPERATURE, SENSOR_TYPE_SUPPLY_TEMPERATURE);
      whole(REG_HOT_WATER_TOP_TEMPERATURE, SENSOR_TYPE_HOT_WATER_TOP_TEMPERATURE);
      whole(REG_HOT_WATER_TEMPERATURE, SENSOR_TYPE_HOT_WATER_TEMPERATURE);
      whole(REG_OUTDOOR_TEMPERATURE, SENSOR_TYPE_OUTDOOR_TEMPERATURE);
#endif
      break;

    case SLAVE_OUTDOOR_UNIT:
#ifdef USE_SENSOR
      tenths(REG_CONDENSER_INLET, SENSOR_TYPE_CONDENSER_INLET_TEMPERATURE);
      tenths(REG_CONDENSER_OUTLET, SENSOR_TYPE_CONDENSER_OUTLET_TEMPERATURE);
      tenths(REG_LIQUID_LINE, SENSOR_TYPE_LIQUID_LINE_TEMPERATURE);
      tenths(REG_DISCHARGE_GAS, SENSOR_TYPE_DISCHARGE_GAS_TEMPERATURE);
      tenths(REG_EVAPORATOR, SENSOR_TYPE_EVAPORATOR_TEMPERATURE);
      tenths(REG_OUTDOOR_UNIT_AIR, SENSOR_TYPE_OUTDOOR_UNIT_AIR_TEMPERATURE);
      tenths(REG_COMPRESSOR_TEMPERATURE, SENSOR_TYPE_COMPRESSOR_TEMPERATURE);
      tenths(REG_OUTDOOR_UNIT_TARGET, SENSOR_TYPE_OUTDOOR_UNIT_TARGET_TEMPERATURE);
      scaled(REG_HIGH_PRESSURE, SENSOR_TYPE_HIGH_PRESSURE, 0.1f);
      scaled(REG_COMPRESSOR_FREQUENCY, SENSOR_TYPE_COMPRESSOR_FREQUENCY, 1.0f);
      scaled(REG_COMPRESSOR_CURRENT, SENSOR_TYPE_COMPRESSOR_CURRENT, 0.1f);
      scaled(REG_OUTDOOR_FAN_SPEED, SENSOR_TYPE_OUTDOOR_FAN_SPEED, 1.0f);
      scaled(REG_EXPANSION_VALVE_POSITION, SENSOR_TYPE_EXPANSION_VALVE_POSITION, 1.0f);
      if (block.get(REG_UNIT_STATE, value))
        this->on_compressor_state_((value & UNIT_STATE_COMPRESSOR) != 0);
      if (block.get(REG_UNIT_STATUS, value))
        this->on_defrost_state_((value & UNIT_STATUS_DEFROST) != 0);
#endif
#ifdef USE_THERMIA_ITEC_ECO_HEAT_ESTIMATE
      if (block.get(REG_CONDENSER_INLET, value))
        this->condenser_inlet_ = static_cast<int16_t>(value) / 10.0f;
      if (block.get(REG_CONDENSER_OUTLET, value))
        this->condenser_outlet_ = static_cast<int16_t>(value) / 10.0f;
#endif
#ifdef USE_BINARY_SENSOR
      if (block.get(REG_UNIT_STATE, value)) {
        this->publish_binary_sensor_(BINARY_SENSOR_TYPE_COMPRESSOR, (value & UNIT_STATE_COMPRESSOR) != 0);
        this->publish_binary_sensor_(BINARY_SENSOR_TYPE_OUTDOOR_FAN, (value & UNIT_STATE_OUTDOOR_FAN) != 0);
        this->publish_binary_sensor_(BINARY_SENSOR_TYPE_CIRCULATION_PUMP, (value & UNIT_STATE_CIRCULATION_PUMP) != 0);
      }
      if (block.get(REG_UNIT_STATUS, value))
        this->publish_binary_sensor_(BINARY_SENSOR_TYPE_DEFROST, (value & UNIT_STATUS_DEFROST) != 0);
#endif
#ifdef USE_THERMIA_ITEC_ECO_SHORT_CYCLING
      if (block.get(REG_UNIT_STATE, value))
        this->count_start_((value & UNIT_STATE_COMPRESSOR) != 0);
#endif
#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
      block.get(REG_UNIT_STATE, this->climate_unit_state_);
      block.get(REG_UNIT_STATUS, this->climate_unit_status_);
      this->update_climate_();
#endif
      break;

    case SLAVE_ROOM_SENSOR:
#ifdef USE_SENSOR
      tenths(REG_ROOM_TEMPERATURE, SENSOR_TYPE_ROOM_TEMPERATURE);
#endif
#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
      if (block.get(REG_ROOM_TEMPERATURE, value)) {
        this->climate_temperature_ = static_cast<int16_t>(value) / 10.0f;
        this->update_climate_();
      }
#endif
      break;

    default:
      break;
  }
}

void ThermiaItecEco::handle_write_(uint8_t slave, const RegisterBlock &block) {
  uint16_t value;
#ifdef USE_SENSOR
  auto setting = [&](uint16_t address, SensorType type) {
    if (block.get(address, value))
      this->publish_sensor_(type, static_cast<int16_t>(value));
  };
#endif

  switch (slave) {
    case SLAVE_CONTROLLER:
#ifdef USE_BINARY_SENSOR
      if (block.get(REG_OUTPUTS, value)) {
        this->publish_binary_sensor_(BINARY_SENSOR_TYPE_HOT_WATER_VALVE, (value & OUTPUT_HOT_WATER_VALVE) != 0);
        this->publish_binary_sensor_(BINARY_SENSOR_TYPE_EXTERNAL_AUX_HEATER, (value & OUTPUT_EXTERNAL_AUX_HEATER) != 0);
        this->publish_binary_sensor_(BINARY_SENSOR_TYPE_IMMERSION_HEATER_1, (value & OUTPUT_IMMERSION_HEATER_1) != 0);
      }
      if (block.get(REG_OUTPUTS_2, value))
        this->publish_binary_sensor_(BINARY_SENSOR_TYPE_IMMERSION_HEATER_2, (value & OUTPUT_2_IMMERSION_HEATER_2) != 0);
#endif
#ifdef USE_SENSOR
      if (block.get(REG_CIRCULATION_PUMP_SPEED, value))
        this->publish_sensor_(SENSOR_TYPE_CIRCULATION_PUMP_SPEED, value);
#endif
#ifdef USE_THERMIA_ITEC_ECO_HEAT_ESTIMATE
      if (block.get(REG_CIRCULATION_PUMP_SPEED, value))
        this->pump_speed_ = value;
#endif
#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
      block.get(REG_OUTPUTS, this->climate_outputs_);
      block.get(REG_OUTPUTS_2, this->climate_outputs_2_);
      this->update_climate_();
#endif
      break;

    case SLAVE_OUTDOOR_UNIT:
#ifdef USE_SENSOR
      if (block.get(REG_TARGET_SUPPLY_TEMPERATURE, value))
        this->publish_sensor_(SENSOR_TYPE_TARGET_SUPPLY_TEMPERATURE, static_cast<int16_t>(value) / 10.0f);
#endif
      if (block.get(REG_MODE_REQUEST, value))
        this->publish_operating_mode_(value);
#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
      if (block.get(REG_MODE_REQUEST, this->climate_mode_))
        this->update_climate_();
#endif
      break;

    case SLAVE_ROOM_SENSOR:
      if (block.get(REG_ROOM_SETPOINT, value))
        this->publish_room_setpoint_(value);
#ifdef USE_BINARY_SENSOR
      if (block.get(REG_ROOM_TOP_UP_STATUS, value))
        this->publish_binary_sensor_(BINARY_SENSOR_TYPE_HOT_WATER_TOP_UP, value == ROOM_TOP_UP_ACTIVE);
#endif
      break;

    case SLAVE_SETTINGS:
#ifdef USE_SENSOR
      setting(REG_HEATING_CURVE, SENSOR_TYPE_HEATING_CURVE);
      setting(REG_HEATING_CURVE_MIN, SENSOR_TYPE_HEATING_CURVE_MIN);
      setting(REG_HEATING_CURVE_MAX, SENSOR_TYPE_HEATING_CURVE_MAX);
      setting(REG_CURVE_CORRECTION_PLUS_5, SENSOR_TYPE_CURVE_CORRECTION_PLUS_5);
      setting(REG_CURVE_CORRECTION_0, SENSOR_TYPE_CURVE_CORRECTION_0);
      setting(REG_CURVE_CORRECTION_MINUS_5, SENSOR_TYPE_CURVE_CORRECTION_MINUS_5);
      setting(REG_HEATING_STOP_TEMPERATURE, SENSOR_TYPE_HEATING_STOP_TEMPERATURE);
      setting(REG_SETBACK_TEMPERATURE, SENSOR_TYPE_SETBACK_TEMPERATURE);
      setting(REG_ROOM_FACTOR, SENSOR_TYPE_ROOM_FACTOR);
#endif
#ifdef USE_BINARY_SENSOR
      if (block.get(REG_HIGH_POWER, value))
        this->publish_binary_sensor_(BINARY_SENSOR_TYPE_HIGH_POWER, value != 0);
#endif
      break;

    default:
      break;
  }
}

void ThermiaItecEco::check_bus_timeout_() {
  if (this->bus_lost_ || millis() - this->last_frame_ms_ <= this->bus_timeout_ms_)
    return;
  this->bus_lost_ = true;
  this->request_pending_ = false;
  ESP_LOGW(TAG, "No valid frame from the heat pump for %" PRIu32 " ms", this->bus_timeout_ms_);
  this->update_warning_();
  this->invalidate_entities_();
}

void ThermiaItecEco::update_warning_() {
  const LogString *reason = nullptr;
  if (this->bus_lost_) {
    reason = LOG_STR("No data from heat pump");
#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
  } else if (this->peer_detected_) {
    reason = LOG_STR("Another room sensor on the bus");
  } else if (this->room_input_missing_) {
    reason = LOG_STR("No current room temperature");
#endif
  }
  // Clears first: a component that already has a warning keeps its old reason
  this->status_clear_warning();
  if (reason != nullptr)
    this->status_set_warning(reason);
}

void ThermiaItecEco::invalidate_entities_() {
#ifdef USE_SENSOR
  for (size_t i = 0; i < SENSOR_TYPE_FIRST_COUNTER; i++)
    this->publish_sensor_(static_cast<SensorType>(i), NAN);
  // What the heat pump does meanwhile is not counted
  this->compressor_running_.reset();
  this->defrosting_.reset();
#endif
#ifdef USE_THERMIA_ITEC_ECO_HEAT_ESTIMATE
  this->pump_speed_ = NAN;
  this->condenser_inlet_ = NAN;
  this->condenser_outlet_ = NAN;
  this->reset_heat_samples_();
#endif
#ifdef USE_BINARY_SENSOR
  for (size_t i = 0; i < BINARY_SENSOR_TYPE_COUNT; i++) {
    // Known without the bus: see check_room_sensor_() and check_short_cycling_()
    if (i != BINARY_SENSOR_TYPE_ROOM_SENSOR_ACTIVE && i != BINARY_SENSOR_TYPE_SHORT_CYCLING &&
        this->binary_sensors_[i] != nullptr)
      this->binary_sensors_[i]->invalidate_state();
  }
#endif
#ifdef USE_THERMIA_ITEC_ECO_SHORT_CYCLING
  this->cycle_running_.reset();
#endif
#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
  this->climate_temperature_ = NAN;
  this->climate_unit_state_ = 0;
  this->climate_unit_status_ = 0;
  this->climate_outputs_ = 0;
  this->climate_outputs_2_ = 0;
  this->update_climate_();
#endif
#ifdef USE_TEXT_SENSOR
  // Text sensors have no unknown state; 0 is not a mode, so this publishes "Unknown"
  if (this->operating_mode_text_sensor_ != nullptr && this->operating_mode_text_sensor_->has_state())
    this->publish_operating_mode_(0);
#endif
}

#ifdef USE_SENSOR
void ThermiaItecEco::publish_sensor_(SensorType type, float value) {
  sensor::Sensor *sens = this->sensors_[type];
  if (sens == nullptr)
    return;
  Deduplicator<float> &dedup = this->sensor_dedup_[type];
  if (std::isnan(value) ? dedup.next_unknown() : dedup.next(value))
    sens->publish_state(value);
}

bool ThermiaItecEco::has_counters_() const {
  return this->sensors_[SENSOR_TYPE_COMPRESSOR_RUN_TIME] != nullptr ||
         this->sensors_[SENSOR_TYPE_COMPRESSOR_STARTS] != nullptr ||
         this->sensors_[SENSOR_TYPE_DEFROST_COUNT] != nullptr;
}

void ThermiaItecEco::on_compressor_state_(bool running) {
  const uint32_t now = App.get_loop_component_start_time();
  // The state after a boot or a lost bus is a starting point, not a start of the compressor
  const bool known = this->compressor_running_.has_value();
  const bool was_running = known && *this->compressor_running_;
  if (was_running) {
    this->compressor_run_ms_ += now - this->compressor_state_ms_;
    this->counters_.compressor_run_s += this->compressor_run_ms_ / 1000;
    this->compressor_run_ms_ %= 1000;
  }
  this->compressor_running_ = running;
  this->compressor_state_ms_ = now;
  if (!this->has_counters_())
    return;
  if (known && running && !was_running)
    this->counters_.compressor_starts++;
  if ((known && running != was_running) || this->counters_.compressor_run_s - this->saved_run_s_ >= COUNTER_SAVE_S)
    this->save_counters_();
  this->publish_counters_();
}

void ThermiaItecEco::on_defrost_state_(bool defrosting) {
  const bool started = defrosting && this->defrosting_.has_value() && !*this->defrosting_;
  this->defrosting_ = defrosting;
  if (!started || !this->has_counters_())
    return;
  this->counters_.defrosts++;
  this->save_counters_();
  this->publish_counters_();
}

void ThermiaItecEco::save_counters_() {
  this->saved_run_s_ = this->counters_.compressor_run_s;
  if (!this->counters_pref_.save(&this->counters_))
    ESP_LOGW(TAG, "Could not store the compressor counters");
}

void ThermiaItecEco::publish_counters_() {
  const uint32_t tenths_of_hours = this->counters_.compressor_run_s / 360;
  this->publish_sensor_(SENSOR_TYPE_COMPRESSOR_RUN_TIME, tenths_of_hours / 10.0f);
  this->publish_sensor_(SENSOR_TYPE_COMPRESSOR_STARTS, this->counters_.compressor_starts);
  this->publish_sensor_(SENSOR_TYPE_DEFROST_COUNT, this->counters_.defrosts);
}
#endif

void ThermiaItecEco::on_shutdown() {
#ifdef USE_SENSOR
  if (this->has_counters_() && this->counters_.compressor_run_s != this->saved_run_s_)
    this->save_counters_();
#endif
#ifdef USE_THERMIA_ITEC_ECO_HEAT_ESTIMATE
  if (this->energy_unsaved_)
    this->save_energy_();
#endif
}

#ifdef USE_THERMIA_ITEC_ECO_HEAT_ESTIMATE
void ThermiaItecEco::sample_heat_() {
  if (this->compressor_running_.has_value() && !std::isnan(this->pump_speed_) && !std::isnan(this->condenser_inlet_) &&
      !std::isnan(this->condenser_outlet_)) {
    const float flow = this->pump_speed_ <= PUMP_STOPPED ? 0.0f : this->pump_speed_ * this->flow_per_pump_percent_;
    // A defrost takes heat out of the water instead of adding it
    const bool heating = *this->compressor_running_ && !this->defrosting_.value_or(false);
    const float heat =
        heating ? std::max(0.0f, flow * WATER_HEAT_CAPACITY * (this->condenser_outlet_ - this->condenser_inlet_))
                : 0.0f;
    this->heat_samples_++;
    this->flow_sum_ += flow;
    this->heat_sum_ += heat;
    const float power = this->power_input_ != nullptr ? this->power_input_->get_state() : NAN;
    if (heating && power >= MIN_COP_POWER) {  // false for NaN
      this->cop_heat_sum_ += heat;
      this->cop_power_sum_ += power;
    }
    if (this->has_energy_())
      this->add_energy_(heat, power);
  }
  if (++this->heat_ticks_ < HEAT_SAMPLES)
    return;

  const bool valid = this->heat_samples_ > 0;
  this->publish_sensor_(SENSOR_TYPE_WATER_FLOW, valid ? this->flow_sum_ / this->heat_samples_ : NAN);
  this->publish_sensor_(SENSOR_TYPE_HEAT_OUTPUT, valid ? this->heat_sum_ / this->heat_samples_ : NAN);
  // From the sums, not the mean of the ratios: samples with little power would weigh too much
  const float cop = this->cop_power_sum_ > 0.0f ? this->cop_heat_sum_ / this->cop_power_sum_ : NAN;
  this->publish_sensor_(SENSOR_TYPE_COP, cop > 0.0f && cop < MAX_COP ? cop : NAN);
  this->reset_heat_samples_();
  if (this->has_energy_()) {
    this->check_cop_periods_();
    this->publish_energy_();
    if (this->energy_unsaved_ && millis() - this->energy_saved_ms_ >= ENERGY_SAVE_MS)
      this->save_energy_();
  }
}

bool ThermiaItecEco::has_energy_() const {
  return this->sensors_[SENSOR_TYPE_HEAT_ENERGY] != nullptr || this->sensors_[SENSOR_TYPE_COP_DAY] != nullptr ||
         this->sensors_[SENSOR_TYPE_COP_SEASON] != nullptr;
}

// Moves the whole units from `rest` to the return value.
static uint32_t take_whole(float &rest) {
  const auto whole = static_cast<uint32_t>(rest);
  rest -= whole;
  return whole;
}

// One sample of heat output and electrical power (NaN when not known), in W.
void ThermiaItecEco::add_energy_(float heat, float power) {
  const float hours = static_cast<float>(this->heat_interval_ms_) / (HEAT_SAMPLES * 3600000.0f);
  this->heat_rest_ += heat * hours;
  if (const uint32_t heat_wh = take_whole(this->heat_rest_); heat_wh > 0) {
    this->energy_.heat_wh += heat_wh;
    this->energy_unsaved_ = true;
  }
  if (std::isnan(power))
    return;
  // All electricity counts, also standby, defrosts and hot water
  this->cop_heat_rest_ += heat * hours;
  this->cop_power_rest_ += std::max(0.0f, power) * hours;
  const uint32_t heat_wh = take_whole(this->cop_heat_rest_);
  const uint32_t power_wh = take_whole(this->cop_power_rest_);
  if (heat_wh == 0 && power_wh == 0)
    return;
  for (CopPeriod *period : {&this->energy_.day, &this->energy_.season}) {
    period->heat_wh += heat_wh;
    period->power_wh += power_wh;
  }
  this->energy_unsaved_ = true;
}

// Starts a new day or season.
void ThermiaItecEco::check_cop_periods_() {
#ifdef USE_THERMIA_ITEC_ECO_TIME
  if (this->clock_ == nullptr)
    return;
  const ESPTime now = this->clock_->now();
  if (!now.is_valid())
    return;
  const uint16_t date = now.month * 100 + now.day_of_month;
  const uint32_t day = now.year * 10000 + date;
  const uint32_t season = date >= this->season_month_ * 100 + this->season_day_ ? now.year : now.year - 1;
  bool changed = false;
  auto check = [&changed](CopPeriod &period, uint32_t key) {
    if (period.key == key)
      return;
    // What was added up before the first valid time belongs to this period
    period = period.key == 0 ? CopPeriod{key, period.heat_wh, period.power_wh} : CopPeriod{key, 0, 0};
    changed = true;
  };
  check(this->energy_.day, day);
  check(this->energy_.season, season);
  if (changed)
    this->save_energy_();
#endif
}

void ThermiaItecEco::save_energy_() {
  this->energy_unsaved_ = false;
  this->energy_saved_ms_ = millis();
  if (!this->energy_pref_.save(&this->energy_))
    ESP_LOGW(TAG, "Could not store the heat energy");
}

void ThermiaItecEco::publish_energy_() {
  auto cop = [](const CopPeriod &period) {
    return period.power_wh >= MIN_COP_WH ? static_cast<float>(period.heat_wh) / static_cast<float>(period.power_wh)
                                         : NAN;
  };
  const uint32_t tenths = this->energy_.heat_wh / 100;  // of a kWh
  this->publish_sensor_(SENSOR_TYPE_HEAT_ENERGY, static_cast<float>(tenths) / 10.0f);
  // Two decimals: a longer value would be published at every update
  this->publish_sensor_(SENSOR_TYPE_COP_DAY, std::round(cop(this->energy_.day) * 100.0f) / 100.0f);
  this->publish_sensor_(SENSOR_TYPE_COP_SEASON, std::round(cop(this->energy_.season) * 100.0f) / 100.0f);
}

void ThermiaItecEco::reset_heat_samples_() {
  this->heat_ticks_ = 0;
  this->heat_samples_ = 0;
  this->flow_sum_ = 0.0f;
  this->heat_sum_ = 0.0f;
  this->cop_heat_sum_ = 0.0f;
  this->cop_power_sum_ = 0.0f;
}
#endif

#ifdef USE_BINARY_SENSOR
void ThermiaItecEco::publish_binary_sensor_(BinarySensorType type, bool state) {
  if (this->binary_sensors_[type] != nullptr)
    this->binary_sensors_[type]->publish_state(state);
}
#endif

#ifdef USE_THERMIA_ITEC_ECO_SHORT_CYCLING
void ThermiaItecEco::count_start_(bool running) {
  // As for the counters: the state after a boot or a lost bus is no start
  const bool started = running && this->cycle_running_.has_value() && !*this->cycle_running_;
  this->cycle_running_ = running;
  if (!started)
    return;
  const uint8_t size = this->short_cycling_starts_ + 1;
  this->start_times_[this->next_start_] = millis();
  this->next_start_ = (this->next_start_ + 1) % size;
  this->start_count_ = std::min<uint8_t>(this->start_count_ + 1, size);
  this->check_short_cycling_();
}

void ThermiaItecEco::check_short_cycling_() {
  // Drop the starts that left the window, oldest first
  const uint8_t size = this->short_cycling_starts_ + 1;
  while (this->start_count_ > 0) {
    const uint8_t oldest = (this->next_start_ + size - this->start_count_) % size;
    if (millis() - this->start_times_[oldest] < this->short_cycling_window_ms_)
      break;
    this->start_count_--;
  }
  this->publish_binary_sensor_(BINARY_SENSOR_TYPE_SHORT_CYCLING, this->start_count_ > this->short_cycling_starts_);
}
#endif

#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
// What the heat pump does for the room: idle while it makes hot water.
climate::ClimateAction ThermiaItecEco::climate_action_() const {
  if ((this->climate_unit_status_ & UNIT_STATUS_DEFROST) != 0)
    return climate::CLIMATE_ACTION_DEFROSTING;
  if ((this->climate_outputs_ & OUTPUT_HOT_WATER_VALVE) != 0)
    return climate::CLIMATE_ACTION_IDLE;
  if ((this->climate_unit_state_ & UNIT_STATE_COMPRESSOR) != 0) {
    if (this->climate_mode_ == MODE_COOLING)
      return climate::CLIMATE_ACTION_COOLING;
    if (this->climate_mode_ != MODE_HOT_WATER)
      return climate::CLIMATE_ACTION_HEATING;
  }
  const bool heater = (this->climate_outputs_ & (OUTPUT_IMMERSION_HEATER_1 | OUTPUT_EXTERNAL_AUX_HEATER)) != 0 ||
                      (this->climate_outputs_2_ & OUTPUT_2_IMMERSION_HEATER_2) != 0;
  return heater ? climate::CLIMATE_ACTION_HEATING : climate::CLIMATE_ACTION_IDLE;
}

void ThermiaItecEco::update_climate_() {
  const uint16_t setpoint = this->pending_setpoint_ != 0 ? this->pending_setpoint_ : this->controller_setpoint_;
  const float target = setpoint != 0 ? setpoint : NAN;
  const climate::ClimateAction action = this->climate_action_();
  auto same = [](float a, float b) { return a == b || (std::isnan(a) && std::isnan(b)); };
  HeatPumpClimate *clim = this->climate_;
  if (this->climate_published_ && same(clim->target_temperature, target) &&
      same(clim->current_temperature, this->climate_temperature_) && clim->action == action)
    return;
  this->climate_published_ = true;
  clim->target_temperature = target;
  clim->current_temperature = this->climate_temperature_;
  clim->action = action;
  clim->publish_state();
}
#endif

void ThermiaItecEco::publish_operating_mode_(uint16_t mode) {
#ifdef USE_TEXT_SENSOR
  if (this->operating_mode_text_sensor_ == nullptr)
    return;
  const char *name;
  switch (mode) {
    case MODE_HEATING:
      name = "Heating";
      break;
    case MODE_HOT_WATER:
      name = "Hot water";
      break;
    case MODE_COOLING:
      name = "Cooling";
      break;
    default:
      name = "Unknown";
      break;
  }
  if (!this->operating_mode_text_sensor_->has_state() || this->operating_mode_text_sensor_->state != name)
    this->operating_mode_text_sensor_->publish_state(name);
#endif
}

void ThermiaItecEco::publish_room_setpoint_(uint16_t setpoint) {
#ifdef USE_SENSOR
  this->publish_sensor_(SENSOR_TYPE_ROOM_SETPOINT, setpoint);
#endif
#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
  this->controller_setpoint_ = setpoint;
  if (this->pending_setpoint_ != 0 && setpoint == this->pending_setpoint_) {
    ESP_LOGI(TAG, "Controller adopted room setpoint %u °C", setpoint);
    this->pending_setpoint_ = 0;
  }
#ifdef USE_NUMBER
  // While a request is pending the number keeps showing the requested value.
  if (this->room_setpoint_number_ != nullptr && this->pending_setpoint_ == 0 &&
      (!this->room_setpoint_number_->has_state() || this->room_setpoint_number_->state != setpoint))
    this->room_setpoint_number_->publish_state(setpoint);
#endif
#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
  this->update_climate_();
#endif
#endif
}

void ThermiaItecEco::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Thermia iTec Eco:\n"
                "  Bus timeout: %" PRIu32 " ms",
                this->bus_timeout_ms_);
#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
  ESP_LOGCONFIG(TAG,
                "  Room sensor emulation: %s\n"
                "    Input timeout: %" PRIu32 " ms",
                this->room_sensor_enabled_ ? "enabled" : "disabled", this->room_input_timeout_ms_);
#endif
#ifdef USE_THERMIA_ITEC_ECO_HEAT_ESTIMATE
  ESP_LOGCONFIG(TAG,
                "  Heat estimate:\n"
                "    Flow: %.4f m³/h per %% pump speed\n"
                "    Update interval: %" PRIu32 " ms",
                this->flow_per_pump_percent_, this->heat_interval_ms_);
  LOG_SENSOR("    ", "Electrical power", this->power_input_);
#endif
#ifdef USE_SENSOR
  for (auto *sens : this->sensors_) {
    if (sens != nullptr)
      LOG_SENSOR("  ", "Sensor", sens);
  }
#endif
#ifdef USE_BINARY_SENSOR
  for (auto *sens : this->binary_sensors_) {
    if (sens != nullptr)
      LOG_BINARY_SENSOR("  ", "Binary sensor", sens);
  }
#endif
#ifdef USE_TEXT_SENSOR
  LOG_TEXT_SENSOR("  ", "Operating mode", this->operating_mode_text_sensor_);
#endif
#ifdef USE_THERMIA_ITEC_ECO_SHORT_CYCLING
  ESP_LOGCONFIG(TAG, "  Short cycling: more than %u starts in %" PRIu32 " s", this->short_cycling_starts_,
                this->short_cycling_window_ms_ / 1000);
#endif
#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
  LOG_CLIMATE("  ", "Climate", this->climate_);
#endif
}

#ifdef USE_THERMIA_ITEC_ECO_ROOM_SENSOR
void ThermiaItecEco::set_room_sensor_enabled(bool enabled) {
  if (enabled == this->room_sensor_enabled_)
    return;
  this->room_sensor_enabled_ = enabled;
  if (!enabled) {
    this->drop_setpoint_request_();
    this->pending_top_up_ = false;
    this->reply_due_ = false;
  }
  ESP_LOGI(TAG, "Room sensor emulation %s", enabled ? "enabled" : "disabled");
}

bool ThermiaItecEco::room_input_fresh_() const {
  if (!this->room_input_seen_)
    return false;
  const float temperature = this->room_temperature_input_->state;
  if (std::isnan(temperature) || temperature < MIN_ROOM_TEMPERATURE || temperature > MAX_ROOM_TEMPERATURE)
    return false;
  return this->room_input_timeout_ms_ == 0 || millis() - this->room_input_ms_ <= this->room_input_timeout_ms_;
}

const LogString *ThermiaItecEco::request_blocked_() const {
  if (!this->room_sensor_enabled_ || this->peer_detected_)
    return LOG_STR("room sensor emulation is off");
  if (!this->room_input_fresh_())
    return LOG_STR("no current room temperature");
  return nullptr;
}

void ThermiaItecEco::show_controller_setpoint_() {
#ifdef USE_NUMBER
  if (this->room_setpoint_number_ != nullptr && this->controller_setpoint_ != 0)
    this->room_setpoint_number_->publish_state(this->controller_setpoint_);
#endif
#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
  this->update_climate_();
#endif
}

void ThermiaItecEco::drop_setpoint_request_() {
  this->pending_setpoint_ = 0;
  this->show_controller_setpoint_();
}

void ThermiaItecEco::check_room_sensor_() {
  const uint32_t now = millis();
#ifdef USE_THERMIA_ITEC_ECO_API_INPUT
  // Home Assistant only sends changes, and an unavailable entity as unknown: while it is connected, the
  // last value is current however old it is
  if (this->room_input_seen_ && api::global_api_server->is_connected_with_state_subscription())
    this->room_input_ms_ = now;
#endif
  const bool fresh = this->room_input_fresh_();

  // Requests wait for the next poll, not for the room temperature to come back hours later
  if ((this->pending_setpoint_ != 0 || this->pending_top_up_) &&
      (!fresh || now - this->request_ms_ >= REQUEST_TIMEOUT_MS)) {
    ESP_LOGW(TAG, "Room sensor request dropped: %s",
             fresh ? "the display does not poll the room sensor" : "no current room temperature");
    this->pending_top_up_ = false;
    if (this->pending_setpoint_ != 0)
      this->drop_setpoint_request_();
  }

  const bool missing = this->room_sensor_enabled_ && !this->peer_detected_ && !fresh &&
                       (this->room_input_seen_ || now - this->setup_ms_ >= ROOM_INPUT_GRACE_MS);
  if (missing != this->room_input_missing_) {
    this->room_input_missing_ = missing;
    if (missing) {
      ESP_LOGW(TAG, "No current room temperature: not answering the display's room sensor polls");
    } else if (fresh) {
      ESP_LOGI(TAG, "Room temperature available again");
    }
    this->update_warning_();
  }

#ifdef USE_BINARY_SENSOR
  this->publish_binary_sensor_(BINARY_SENSOR_TYPE_ROOM_SENSOR_ACTIVE,
                               this->room_sensor_enabled_ && !this->peer_detected_ && fresh && this->replied_ &&
                                   now - this->reply_ms_ < ROOM_SENSOR_ACTIVE_MS);
#endif
}

void ThermiaItecEco::request_room_setpoint(float setpoint) {
  const auto value = static_cast<uint16_t>(std::lround(clamp<float>(setpoint, MIN_ROOM_SETPOINT, MAX_ROOM_SETPOINT)));
  if (const LogString *reason = this->request_blocked_()) {
    ESP_LOGW(TAG, "Room setpoint %u °C not requested: %s", value, LOG_STR_ARG(reason));
    // Instead of the rejected value
    this->show_controller_setpoint_();
    return;
  }
  this->setpoint_replies_ = 0;
  this->request_ms_ = millis();
  this->pending_setpoint_ = value == this->controller_setpoint_ ? 0 : value;
  ESP_LOGD(TAG, "Requesting room setpoint %u °C", value);
#ifdef USE_NUMBER
  if (this->room_setpoint_number_ != nullptr)
    this->room_setpoint_number_->publish_state(value);
#endif
#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
  this->update_climate_();
#endif
}

void ThermiaItecEco::request_hot_water_top_up() {
  if (const LogString *reason = this->request_blocked_()) {
    ESP_LOGW(TAG, "Hot water top-up not requested: %s", LOG_STR_ARG(reason));
    return;
  }
  ESP_LOGD(TAG, "Requesting hot water top-up");
  this->request_ms_ = millis();
  this->pending_top_up_ = true;
}

void ThermiaItecEco::on_room_sensor_poll_() {
  if (!this->room_sensor_enabled_ || this->peer_detected_)
    return;
  if (!this->room_input_fresh_()) {
    ESP_LOGV(TAG, "No fresh room temperature: not answering the room sensor poll");
    return;
  }
  this->reply_due_ = true;
}

void ThermiaItecEco::send_room_sensor_reply_() {
  if (this->pending_setpoint_ != 0 && this->setpoint_replies_++ >= MAX_SETPOINT_REPLIES) {
    ESP_LOGW(TAG, "Controller did not adopt room setpoint %u °C", this->pending_setpoint_);
    this->drop_setpoint_request_();
  }
  const float temperature = this->room_temperature_input_->state;
  const auto raw_temperature = static_cast<int16_t>(std::lround(temperature * 10.0f));

  // FC23 reply: three registers, room temperature x10, setpoint request, top-up request.
  std::array<uint8_t, 11> &reply = this->last_reply_;
  reply[0] = SLAVE_ROOM_SENSOR;
  reply[1] = FUNCTION_READ_WRITE_MULTIPLE;
  reply[2] = 2 * ROOM_SENSOR_READ_COUNT;
  put_be16(&reply[3], static_cast<uint16_t>(raw_temperature));
  put_be16(&reply[5], this->pending_setpoint_);
  put_be16(&reply[7], this->pending_top_up_ ? 1 : 0);
  put_le16(&reply[9], crc16(reply.data(), reply.size() - 2));
  if (this->pending_top_up_)
    ESP_LOGI(TAG, "Sending hot water top-up request");
  this->pending_top_up_ = false;

  // Keep the Modbus frame gap after the display's poll.
  const uint32_t since_rx = micros() - this->last_rx_us_;
  if (since_rx < FRAME_GAP_US)
    delayMicroseconds(FRAME_GAP_US - since_rx);
  this->write_array(reply.data(), reply.size());
  this->echo_expected_ = true;
  this->replied_ = true;
  this->reply_ms_ = millis();
  ESP_LOGV(TAG, "Room sensor reply: %.1f °C, setpoint request %u", temperature, this->pending_setpoint_);
#ifdef USE_SENSOR
  this->publish_sensor_(SENSOR_TYPE_ROOM_TEMPERATURE, raw_temperature / 10.0f);
#endif
#ifdef USE_THERMIA_ITEC_ECO_CLIMATE
  this->climate_temperature_ = raw_temperature / 10.0f;
  this->update_climate_();
#endif
}

void ThermiaItecEco::on_room_sensor_peer_() {
  if (this->peer_detected_)
    return;
  this->peer_detected_ = true;
  this->reply_due_ = false;
  this->pending_top_up_ = false;
  this->drop_setpoint_request_();
  ESP_LOGW(TAG, "Another room sensor answers on the bus: room sensor emulation stays off");
  this->update_warning_();
}
#endif

}  // namespace esphome::thermia_itec_eco

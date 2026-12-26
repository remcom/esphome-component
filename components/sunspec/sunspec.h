#pragma once

#include <array>
#include <cmath>
#include <memory>

#include "esphome/components/sensor/sensor.h"
#include "esphome/components/sensor/sensor_with_dedup.h"
#include "esphome/components/socket/ipv4_allow.h"
#include "esphome/components/socket/socket.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/helpers.h"

#ifdef USE_BINARY_SENSOR
#include "esphome/components/binary_sensor/binary_sensor.h"
#endif
#ifdef USE_SUNSPEC_MODBUS_CONTROLLER
#include "esphome/components/modbus_controller/modbus_controller.h"
#endif
#ifdef USE_SUNSPEC_POWER_LIMIT_NUMBER
#include "esphome/components/number/number.h"
#endif

namespace esphome::sunspec {

static constexpr uint16_t BASE_ADDR = 40000;
#ifdef USE_SUNSPEC_STRINGS
// Model 160 (Multiple MPPT): a header, then one block per string. USE_SUNSPEC_STRINGS is the largest
// number of strings of all instances.
static constexpr uint16_t MPPT_HEADER_LEN = 10;
static constexpr uint16_t MPPT_STRING_LEN = 20;
static constexpr uint16_t MPPT_MAX_LEN = MPPT_HEADER_LEN + USE_SUNSPEC_STRINGS * MPPT_STRING_LEN;
#else
static constexpr uint16_t MPPT_MAX_LEN = 0;
#endif
static constexpr uint16_t REG_MPPT = 40176;                // or the end model
static constexpr uint16_t REG_COUNT = 178 + MPPT_MAX_LEN;  // 40000-40177, incl. end model header
static constexpr uint16_t MAX_BUF = 260;
static constexpr uint32_t IDLE_TIMEOUT_MS = 300000;  // reap clients silent for 5 minutes

// SunSpec sentinel values for "not implemented"
static constexpr uint16_t NI_INT16 = 0x8000;   // int16 / sunssf not implemented
static constexpr uint16_t NI_UINT16 = 0xFFFF;  // uint16 / enum16 not implemented

// SunSpec inverter operating states (St)
static constexpr uint16_t ST_OFF = 1;
static constexpr uint16_t ST_SLEEPING = 2;
static constexpr uint16_t ST_MPPT = 4;
static constexpr uint16_t ST_FAULT = 7;

// Model 123 (Immediate Controls) register addresses
static constexpr uint16_t REG_CONN = 40154;
static constexpr uint16_t REG_WMAXLIMPCT = 40155;
static constexpr uint16_t REG_WMAXLIMPCT_RVRTTMS = 40157;
static constexpr uint16_t REG_WMAXLIM_ENA = 40159;
static constexpr uint16_t REG_OUTPFSET_ENA = 40164;
static constexpr uint16_t REG_VARPCT_ENA = 40172;
static constexpr uint16_t WMAXLIMPCT_MAX = 10000;  // 100.00 % at SF=-2
// Writable window (WinTms/RvrtTms/Ena flags etc.); scale factors at 40173-40175 are read-only
static constexpr uint16_t WRITABLE_FIRST = 40152;
static constexpr uint16_t WRITABLE_LAST = 40172;

// Slots for tracking per-sensor freshness (see sensor_last_update_)
enum SensorSlot : uint8_t {
  SLOT_AC_POWER = 0,
  SLOT_AC_VOLTAGE,      // single phase: PhVphA; three phase: phase A voltage
  SLOT_AC_CURRENT,      // total current
  SLOT_AC_CURRENT_PHA,  // three phase only
  SLOT_AC_CURRENT_PHB,
  SLOT_AC_CURRENT_PHC,
  SLOT_AC_VOLTAGE_PHB,
  SLOT_AC_VOLTAGE_PHC,
  SLOT_AC_FREQUENCY,
  SLOT_TEMPERATURE,
  SLOT_ENERGY,
  SLOT_DC_POWER,
  SLOT_DC_VOLTAGE,
  SLOT_DC_CURRENT,
  SLOT_APPARENT_POWER,
  SLOT_REACTIVE_POWER,
  SLOT_POWER_FACTOR,
  SLOT_COUNT,
};

#ifdef USE_SUNSPEC_STRINGS
enum StringValue : uint8_t {
  STRING_VALUE_POWER = 0,
  STRING_VALUE_VOLTAGE,
  STRING_VALUE_CURRENT,
  STRING_VALUE_ENERGY,
  STRING_VALUE_TEMPERATURE,
  STRING_VALUE_COUNT,
};

// One string (MPPT input) of the inverter
struct SolarString {
  const char *name{""};
  sensor::Sensor *sensors[STRING_VALUE_COUNT]{};
  uint32_t last_update[STRING_VALUE_COUNT]{};
};
#endif

struct Client {
  std::unique_ptr<socket::Socket> sock;
  uint8_t buf[MAX_BUF];
  uint16_t buf_len{0};
  uint32_t last_recv_ms{0};
};

class SunspecComponent : public Component {
  SUB_SENSOR_WITH_DEDUP(power_limit, float)
  SUB_SENSOR_WITH_DEDUP(connected_clients, uint8_t)
#ifdef USE_BINARY_SENSOR
  SUB_BINARY_SENSOR(limiting)
  SUB_BINARY_SENSOR(limit_mismatch)
#endif

 public:
  // String arguments must outlive the component (codegen passes string literals)
  SunspecComponent(const char *manufacturer, const char *model, uint32_t rated_power, int8_t power_sf,
                   sensor::Sensor *ac_power, sensor::Sensor *ac_voltage, sensor::Sensor *ac_frequency,
                   sensor::Sensor *temperature)
      : manufacturer_(manufacturer), model_(model), rated_power_(rated_power), power_sf_(power_sf) {
    this->sensors_[SLOT_AC_POWER] = ac_power;
    this->sensors_[SLOT_AC_VOLTAGE] = ac_voltage;
    this->sensors_[SLOT_AC_FREQUENCY] = ac_frequency;
    this->sensors_[SLOT_TEMPERATURE] = temperature;
  }

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void set_port(uint16_t port) { this->port_ = port; }
  void set_max_connections(uint8_t n) { this->max_connections_ = n; }
  void set_unit_address(uint8_t addr) { this->unit_address_ = addr; }
  void set_stale_timeout(uint32_t timeout_ms) { this->stale_timeout_ms_ = timeout_ms; }
  void set_model_id(uint16_t model_id) { this->model_id_ = model_id; }
  void set_serial_number(const char *s) { this->serial_number_ = s; }
  void set_version(const char *s) { this->version_ = s; }
#ifdef USE_SOCKET_IPV4_ALLOW
  void set_allow(const socket::Ipv4AllowEntry *entries, size_t count) { this->allow_.set(entries, count); }
#endif

  void set_ac_current(sensor::Sensor *s) { this->sensors_[SLOT_AC_CURRENT] = s; }
  void set_ac_current_phase_a(sensor::Sensor *s) { this->sensors_[SLOT_AC_CURRENT_PHA] = s; }
  void set_ac_current_phase_b(sensor::Sensor *s) { this->sensors_[SLOT_AC_CURRENT_PHB] = s; }
  void set_ac_current_phase_c(sensor::Sensor *s) { this->sensors_[SLOT_AC_CURRENT_PHC] = s; }
  void set_ac_voltage_phase_b(sensor::Sensor *s) { this->sensors_[SLOT_AC_VOLTAGE_PHB] = s; }
  void set_ac_voltage_phase_c(sensor::Sensor *s) { this->sensors_[SLOT_AC_VOLTAGE_PHC] = s; }
  void set_energy_total(sensor::Sensor *s) { this->sensors_[SLOT_ENERGY] = s; }
  void set_dc_power(sensor::Sensor *s) { this->sensors_[SLOT_DC_POWER] = s; }
  void set_dc_voltage(sensor::Sensor *s) { this->sensors_[SLOT_DC_VOLTAGE] = s; }
  void set_dc_current(sensor::Sensor *s) { this->sensors_[SLOT_DC_CURRENT] = s; }
  void set_apparent_power(sensor::Sensor *s) { this->sensors_[SLOT_APPARENT_POWER] = s; }
  void set_reactive_power(sensor::Sensor *s) { this->sensors_[SLOT_REACTIVE_POWER] = s; }
  void set_power_factor(sensor::Sensor *s) { this->sensors_[SLOT_POWER_FACTOR] = s; }
#ifdef USE_SUNSPEC_FAULT
  void set_fault(binary_sensor::BinarySensor *s) { this->fault_ = s; }
#endif

#ifdef USE_SUNSPEC_STRINGS
  /// The name must outlive the component (codegen passes string literals)
  void add_string(const char *name) { this->strings_[this->string_count_++].name = name; }
  void set_string_sensor(uint8_t index, StringValue value, sensor::Sensor *s) {
    this->strings_[index].sensors[value] = s;
  }
#endif
#ifdef USE_SUNSPEC_LIMIT_FEEDBACK
  /// The limit the inverter reports, in percent; compared with the requested one after `delay_ms`
  void set_limit_feedback(sensor::Sensor *s, uint32_t delay_ms) {
    this->limit_feedback_ = s;
    this->limit_feedback_delay_ms_ = delay_ms;
  }
#endif

  /// Revert timeout for clients that leave WMaxLimPct_RvrtTms at "not implemented"; 0 = none
  void set_default_revert_timeout(uint32_t timeout_ms) { this->default_revert_ms_ = timeout_ms; }
  /// Disable the limit this long after boot unless a limit command arrives first
  void set_restore_full_power_after(uint32_t delay_ms) { this->restore_full_power_ms_ = delay_ms; }

#ifdef USE_SUNSPEC_MODBUS_CONTROLLER
  void set_modbus_controller(modbus_controller::ModbusController *ctrl, uint16_t reg, uint16_t multiply) {
    this->controller_ = ctrl;
    this->power_limit_register_ = reg;
    this->power_limit_multiply_ = multiply;
    this->limit_writer_.set_parent(ctrl->hub());
    this->limit_writer_.set_address(ctrl->device_address());
  }
#endif
#ifdef USE_SUNSPEC_POWER_LIMIT_NUMBER
  void set_power_limit_number(number::Number *n) { this->power_limit_number_ = n; }
#endif

  template<typename F> void add_on_power_limit_callback(F &&callback) {
    this->power_limit_callback_.add(std::forward<F>(callback));
  }
  /// Last commanded power limit in percent of nameplate power (WMaxLimPct, SF=-2)
  float get_power_limit_pct() const { return this->get_reg_(REG_WMAXLIMPCT) * 0.01f; }
  /// Whether the commanded power limit is enabled (WMaxLim_Ena)
  bool get_power_limit_enabled() const { return this->get_reg_(REG_WMAXLIM_ENA) == 1; }

 protected:
  // Sentinels for a limit, next to WMaxLimPct raw values
  static constexpr uint32_t LIMIT_DISABLED = 0x10000;  // above any valid WMaxLimPct
  static constexpr uint32_t LIMIT_UNKNOWN = 0x10001;   // nothing forwarded since boot

  // Config
  uint16_t port_{502};
  uint8_t max_connections_{4};
  uint8_t unit_address_{1};
  uint32_t stale_timeout_ms_{300000};
  uint16_t model_id_{101};  // 101 = single phase, 103 = three phase
  const char *manufacturer_;
  const char *model_;
  const char *serial_number_{""};
  const char *version_{"1.0"};
  uint32_t rated_power_;
  int8_t power_sf_;  // shared by W, DCW and WRtg so large inverters fit in 16-bit registers

  // Sensors indexed by SensorSlot (ac_power, ac_voltage, ac_frequency,
  // temperature required; the rest optional)
  sensor::Sensor *sensors_[SLOT_COUNT]{};
  uint32_t sensor_last_update_[SLOT_COUNT]{};
  bool slot_fresh_[SLOT_COUNT]{};
#ifdef USE_SUNSPEC_FAULT
  binary_sensor::BinarySensor *fault_{nullptr};
#endif

#ifdef USE_SUNSPEC_STRINGS
  std::array<SolarString, USE_SUNSPEC_STRINGS> strings_{};
  uint8_t string_count_{0};
#endif

#ifdef USE_SUNSPEC_LIMIT_FEEDBACK
  sensor::Sensor *limit_feedback_{nullptr};
  uint32_t limit_feedback_delay_ms_{0};
  uint32_t requested_limit_{LIMIT_UNKNOWN};
  uint32_t requested_at_ms_{0};
  bool limit_mismatch_{false};
#endif

  // Power limit write-back
#ifdef USE_SUNSPEC_MODBUS_CONTROLLER
  modbus_controller::ModbusController *controller_{nullptr};
  uint16_t power_limit_register_{0};
  uint16_t power_limit_multiply_{1};  // register units per percent
  // Writes the limit on the controller's bus; a failed write is reported back and retried
  class LimitWriter : public modbus::ModbusClientDevice {
   public:
    explicit LimitWriter(SunspecComponent *parent) : component_(parent) {}

   protected:
    void on_response(std::span<const uint8_t> request_pdu, std::span<const uint8_t> response_pdu) override;
    void on_error(std::span<const uint8_t> request_pdu, modbus::ExceptionCode exception_code) override;
    bool on_no_response(std::span<const uint8_t> request_pdu) override;
    void on_not_sent(std::span<const uint8_t> request_pdu) override;
    SunspecComponent *component_;
  };
  LimitWriter limit_writer_{this};
  void on_limit_write_failed_(const char *reason);
  uint32_t limit_retry_delay_ms_{0};  // doubles with every failed write; 0 = last write not failed
#endif
#ifdef USE_SUNSPEC_POWER_LIMIT_NUMBER
  number::Number *power_limit_number_{nullptr};
  bool power_limit_number_range_ok_() const;
#endif
  LazyCallbackManager<void(float, bool)> power_limit_callback_;  // allocates only with on_power_limit
  // Last limit forwarded to the inverter: WMaxLimPct raw value or a sentinel
  uint32_t applied_limit_{LIMIT_UNKNOWN};
  uint32_t applied_at_ms_{0};
  // WMaxLimPct_RvrtTms: revert to WMaxLim_Ena = 0 when no new limit command arrives in time
  uint32_t revert_start_ms_{0};
  uint32_t revert_after_ms_{0};  // 0 = no revert pending
  uint32_t default_revert_ms_{0};
  optional<uint32_t> restore_full_power_ms_{};

  // Register bank
  uint16_t registers_[REG_COUNT]{};
  uint16_t reg_count_{178};  // served; fewer than REG_COUNT when another instance has more strings

  // TCP server
  std::unique_ptr<socket::ListenSocket> server_;
  std::unique_ptr<Client[]> clients_;
#ifdef USE_SOCKET_IPV4_ALLOW
  socket::Ipv4Allow allow_;  // allowed_ips; empty allows every peer
#endif

  // Internal helpers
  void init_static_registers_();
  void encode_string_(uint16_t *dest, const char *s, uint8_t reg_count);
  void update_slot_(uint8_t slot);
  void check_stale_slots_();
#ifdef USE_SUNSPEC_STRINGS
  void init_strings_();
  void update_string_(uint8_t index);
  float string_value_(const SolarString &str, StringValue value) const;
#endif
#ifdef USE_SUNSPEC_LIMIT_FEEDBACK
  void check_limit_feedback_();
#endif
  void accept_clients_(uint32_t now);
  void process_client_(Client &c, uint32_t now);
  void process_frames_(Client &c);
  void handle_frame_(Client &c, uint16_t frame_len);
  void send_response_(Client &c, uint16_t txid, uint8_t uid, const uint8_t *pdu, uint16_t pdu_len);
  void send_exception_(Client &c, uint16_t txid, uint8_t uid, uint8_t fc, uint8_t code);
  void on_limit_command_();
  void apply_power_limit_();
  void forward_power_limit_();
  void close_client_(Client &c);
  void publish_connected_clients_();
  void publish_power_limit_();
  uint8_t client_index_(const Client &c) const { return static_cast<uint8_t>(&c - this->clients_.get()); }
  // Sensor state, or NaN when unset / never updated / stale
  float fresh_state_(uint8_t slot);
  // Whether the total current point has any source (sensor or P/V derivation)
  bool has_current_source_() const { return this->sensors_[SLOT_AC_CURRENT] != nullptr || this->model_id_ == 101; }

  // Register helpers
  uint16_t get_reg_(uint16_t addr) const { return this->registers_[addr - BASE_ADDR]; }
  void set_reg_(uint16_t addr, uint16_t v) { this->registers_[addr - BASE_ADDR] = v; }
  // Convert float to int16/uint16 with given scale factor (e.g. sf=-2 → multiply
  // by 100); NaN maps to the type's "not implemented" sentinel
  static uint16_t to_sf(float val, int sf);
  static uint16_t to_u16_sf(float val, int sf);
};

}  // namespace esphome::sunspec

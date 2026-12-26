#include "sunspec.h"

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cmath>
#include <cstring>

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::sunspec {

ESPHOME_LOG_TAG(TAG, "sunspec");

// Re-forward an unchanged power limit this often, so a write the inverter missed is retried
static constexpr uint32_t LIMIT_REFRESH_MS = 300000;
#ifdef USE_SUNSPEC_LIMIT_FEEDBACK
static constexpr float LIMIT_TOLERANCE = 1.0f;  // %, inverters round
#endif
static constexpr const char *RESTORE_TIMER = "restore_full_power";
#ifdef USE_SUNSPEC_MODBUS_CONTROLLER
// First retry of a failed limit write; the delay doubles up to LIMIT_REFRESH_MS (inverters are offline at night)
static constexpr uint32_t LIMIT_RETRY_MS = 5000;
static constexpr const char *LIMIT_RETRY_TIMER = "limit_retry";
#endif

// ---------- helpers ----------

// 10^exp for the scale-factor exponents used here (-2..2)
static float pow10_exp(int exp) {
  static constexpr float POW10[] = {0.01f, 0.1f, 1.0f, 10.0f, 100.0f};
  return POW10[exp + 2];
}

uint16_t SunspecComponent::to_sf(float val, int sf) {
  if (std::isnan(val))
    return NI_INT16;
  float scaled = val * pow10_exp(-sf);
  if (scaled > 32767.0f)
    return 32767;
  if (scaled < -32767.0f)  // -32768 (0x8000) is the "not implemented" sentinel
    return static_cast<uint16_t>(static_cast<int16_t>(-32767));
  return static_cast<uint16_t>(static_cast<int16_t>(std::lround(scaled)));
}

uint16_t SunspecComponent::to_u16_sf(float val, int sf) {
  if (std::isnan(val))
    return NI_UINT16;
  float scaled = val * pow10_exp(-sf);
  // Cap below the 0xFFFF "not implemented" sentinel
  if (scaled < 0.0f)
    return 0;
  if (scaled > 65534.0f)
    return 65534;
  return static_cast<uint16_t>(std::lround(scaled));
}

static uint16_t sunssf(int sf) { return static_cast<uint16_t>(static_cast<int16_t>(sf)); }

// Registers that make up a power limit command (value, enable, revert timeout)
static bool is_limit_register(uint16_t addr) {
  return addr == REG_WMAXLIMPCT || addr == REG_WMAXLIM_ENA || addr == REG_WMAXLIMPCT_RVRTTMS;
}

// Range check for writable Model 123 points; out-of-range values get exception 0x03, and so do
// commands this bridge cannot carry out (disconnect, power factor and reactive power control)
static bool is_valid_control_value(uint16_t addr, uint16_t val) {
  switch (addr) {
    case REG_WMAXLIMPCT:
      return val <= WMAXLIMPCT_MAX;
    case REG_WMAXLIM_ENA:
      return val <= 1;
    case REG_CONN:
      return val == 1;
    case REG_OUTPFSET_ENA:
    case REG_VARPCT_ENA:
      return val == 0;
    default:
      return true;
  }
}

float SunspecComponent::fresh_state_(uint8_t slot) {
  sensor::Sensor *s = this->sensors_[slot];
  if (s == nullptr || !s->has_state())
    return NAN;
  if (this->stale_timeout_ms_ > 0 && millis() - this->sensor_last_update_[slot] >= this->stale_timeout_ms_)
    return NAN;
  return s->get_state();
}

void SunspecComponent::encode_string_(uint16_t *dest, const char *s, uint8_t reg_count) {
  // Pack ASCII bytes as big-endian uint16 pairs, null-padded
  size_t len = strnlen(s, reg_count * 2u);
  for (uint8_t i = 0; i < reg_count; i++) {
    uint8_t hi = (i * 2u < len) ? static_cast<uint8_t>(s[i * 2]) : 0;
    uint8_t lo = (i * 2u + 1 < len) ? static_cast<uint8_t>(s[i * 2 + 1]) : 0;
    dest[i] = encode_uint16(hi, lo);
  }
}

// An acc32 in Wh from a sensor in kWh
static uint32_t kwh_to_wh(float kwh) {
  return static_cast<uint32_t>(std::min(static_cast<double>(kwh) * 1000.0, 4294967295.0));
}

// ---------- static register map ----------

void SunspecComponent::init_static_registers_() {
  // Initialise entire bank to 0xFFFF (SunSpec uint16 "not implemented")
  for (auto &reg : this->registers_)
    reg = NI_UINT16;

  // --- Common Block (Model 1) ---
  this->set_reg_(40000, 0x5375);  // SunS marker high
  this->set_reg_(40001, 0x6e53);  // SunS marker low
  this->set_reg_(40002, 1);       // Model ID
  this->set_reg_(40003, 66);      // Length (data registers only)

  this->encode_string_(&this->registers_[4], this->manufacturer_, 16);    // 40004-40019
  this->encode_string_(&this->registers_[20], this->model_, 16);          // 40020-40035
  this->encode_string_(&this->registers_[36], "", 8);                     // 40036-40043 (options, empty)
  this->encode_string_(&this->registers_[44], this->version_, 8);         // 40044-40051
  this->encode_string_(&this->registers_[52], this->serial_number_, 16);  // 40052-40067

  this->set_reg_(40068, this->unit_address_);  // DA (Modbus device address)
  this->set_reg_(40069, 0);                    // Padding

  // --- Inverter Block (Model 101 single phase / 103 three phase) ---
  this->set_reg_(40070, this->model_id_);  // Model ID
  this->set_reg_(40071, 50);               // Length
  // 40072-40075: A/AphA/AphB/AphC -- updated in update_slot_()
  bool has_current = this->has_current_source_() || this->sensors_[SLOT_AC_CURRENT_PHA] != nullptr ||
                     this->sensors_[SLOT_AC_CURRENT_PHB] != nullptr || this->sensors_[SLOT_AC_CURRENT_PHC] != nullptr;
  this->set_reg_(40076, has_current ? sunssf(-2) : NI_INT16);  // A_SF
  // 40077-40079: phase-to-phase voltage AB/BC/CA -- stay NI
  // 40080-40082: PhVphA/BN/CN -- updated in update_slot_() where configured
  this->set_reg_(40083, sunssf(-1));               // V_SF = -1
  this->set_reg_(40084, NI_INT16);                 // W -- updated in update_slot_()
  this->set_reg_(40085, sunssf(this->power_sf_));  // W_SF
  // 40086: Hz -- updated in update_slot_()
  this->set_reg_(40087, sunssf(-2));  // Hz_SF = -2
  // 40088-40093: VA/VAr/PF and their SFs -- int16 "not implemented" unless configured
  for (uint16_t addr = 40088; addr <= 40093; addr++)
    this->set_reg_(addr, NI_INT16);
  if (this->sensors_[SLOT_APPARENT_POWER] != nullptr)
    this->set_reg_(40089, sunssf(this->power_sf_));  // VA_SF
  if (this->sensors_[SLOT_REACTIVE_POWER] != nullptr)
    this->set_reg_(40091, sunssf(this->power_sf_));  // VAr_SF
  if (this->sensors_[SLOT_POWER_FACTOR] != nullptr)
    this->set_reg_(40093, sunssf(-2));  // PF_SF (PF is in percent)
  this->set_reg_(40094, 0);             // WH high -- updated in update_slot_()
  this->set_reg_(40095, 0);             // WH low
  this->set_reg_(40096, 0);             // WH_SF = 0
  this->set_reg_(40097, NI_UINT16);     // DCA -- updated in update_slot_() if configured
  this->set_reg_(40098, this->sensors_[SLOT_DC_CURRENT] != nullptr ? sunssf(-2) : NI_INT16);             // DCA_SF
  this->set_reg_(40099, NI_UINT16);                                                                      // DCV
  this->set_reg_(40100, this->sensors_[SLOT_DC_VOLTAGE] != nullptr ? sunssf(-1) : NI_INT16);             // DCV_SF
  this->set_reg_(40101, NI_INT16);                                                                       // DCW
  this->set_reg_(40102, this->sensors_[SLOT_DC_POWER] != nullptr ? sunssf(this->power_sf_) : NI_INT16);  // DCW_SF
  this->set_reg_(40103, NI_INT16);    // TmpCab -- updated in update_slot_()
  this->set_reg_(40104, NI_INT16);    // TmpSnk
  this->set_reg_(40105, NI_INT16);    // TmpTrns
  this->set_reg_(40106, NI_INT16);    // TmpOt
  this->set_reg_(40107, sunssf(-1));  // Tmp_SF = -1
  this->set_reg_(40108, ST_OFF);      // St (updated in update_slot_())
  // 40109: StVnd -- stays NI
  // 40110-40121: Evt1/Evt2/EvtVnd1-4 = 0 (no events)
  for (uint16_t addr = 40110; addr <= 40121; addr++)
    this->set_reg_(addr, 0);

  // --- Nameplate Block (Model 120) ---
  this->set_reg_(40122, 120);                                                                 // Model ID
  this->set_reg_(40123, 26);                                                                  // Length
  this->set_reg_(40124, 4);                                                                   // DER type = PV
  this->set_reg_(40125, to_u16_sf(static_cast<float>(this->rated_power_), this->power_sf_));  // WRtg
  this->set_reg_(40126, sunssf(this->power_sf_));                                             // WRtg_SF
  // VARtg, ARtg, WHRtg, AhrRtg, MaxChaRte, MaxDisChaRte (uint16) stay NI; the int16 ratings and the
  // scale factors in between have their own "not implemented" value
  for (uint16_t addr : {40128, 40129, 40130, 40131, 40132, 40133, 40135, 40136, 40137, 40138, 40139, 40140, 40142,
                        40144, 40146, 40148, 40149})
    this->set_reg_(addr, NI_INT16);

  // --- Immediate Controls Block (Model 123) ---
  this->set_reg_(40150, 123);  // Model ID
  this->set_reg_(40151, 24);   // Length
  // 40152-40153: Conn_WinTms / Conn_RvrtTms -- stay NI
  this->set_reg_(REG_CONN, 1);                     // Conn = connected
  this->set_reg_(REG_WMAXLIMPCT, WMAXLIMPCT_MAX);  // WMaxLimPct default = 100.00 % (SF=-2)
  // 40156-40158: WMaxLimPct WinTms/RvrtTms/RmpTms -- stay NI (RvrtTms is honoured when written)
  this->set_reg_(REG_WMAXLIM_ENA, 0);  // WMaxLim_Ena = 0 (disabled)
  this->set_reg_(40160, NI_INT16);     // OutPFSet
  // 40161-40163: OutPFSet WinTms/RvrtTms/RmpTms -- stay NI
  this->set_reg_(REG_OUTPFSET_ENA, 0);  // OutPFSet_Ena = 0 (disabled)
  this->set_reg_(40165, NI_INT16);      // VArWMaxPct
  this->set_reg_(40166, NI_INT16);      // VArMaxPct
  this->set_reg_(40167, NI_INT16);      // VArAvalPct
  // 40168-40170: VArPct WinTms/RvrtTms/RmpTms -- stay NI
  // 40171: VArPct_Mod -- stays NI
  this->set_reg_(REG_VARPCT_ENA, 0);  // VArPct_Ena = 0 (disabled)
  this->set_reg_(40173, sunssf(-2));  // WMaxLimPct_SF = -2 (0.01 %)
  this->set_reg_(40174, NI_INT16);    // OutPFSet_SF
  this->set_reg_(40175, NI_INT16);    // VArPct_SF

#ifdef USE_SUNSPEC_STRINGS
  if (this->string_count_ > 0)
    this->init_strings_();
#endif

  // --- End Model (ID 0xFFFF, length 0) ---
  this->registers_[this->reg_count_ - 2] = 0xFFFF;
  this->registers_[this->reg_count_ - 1] = 0;
}

#ifdef USE_SUNSPEC_STRINGS
// --- Multiple MPPT Block (Model 160) ---
void SunspecComponent::init_strings_() {
  const uint16_t length = MPPT_HEADER_LEN + this->string_count_ * MPPT_STRING_LEN;
  this->reg_count_ += length;
  this->set_reg_(REG_MPPT, 160);                          // Model ID
  this->set_reg_(REG_MPPT + 1, length - 2);               // Length
  this->set_reg_(REG_MPPT + 2, sunssf(-2));               // DCA_SF
  this->set_reg_(REG_MPPT + 3, sunssf(-1));               // DCV_SF
  this->set_reg_(REG_MPPT + 4, sunssf(this->power_sf_));  // DCW_SF
  this->set_reg_(REG_MPPT + 5, 0);                        // DCWH_SF
  this->set_reg_(REG_MPPT + 6, 0);                        // Evt (no events)
  this->set_reg_(REG_MPPT + 7, 0);
  this->set_reg_(REG_MPPT + 8, this->string_count_);  // N
  // TmsPer -- stays NI

  for (uint8_t i = 0; i < this->string_count_; i++) {
    const uint16_t base = REG_MPPT + MPPT_HEADER_LEN + i * MPPT_STRING_LEN;
    this->set_reg_(base, i + 1);  // ID
    this->encode_string_(&this->registers_[base + 1 - BASE_ADDR], this->strings_[i].name, 8);
    // +9..+17: DCA, DCV, DCW, DCWH (2), Tms (2, stays NI), Tmp, DCSt -- updated in update_string_()
    this->set_reg_(base + 12, 0);  // DCWH: 0 is "not implemented" for an accumulator
    this->set_reg_(base + 13, 0);
    this->set_reg_(base + 18, 0);  // DCEvt (no events)
    this->set_reg_(base + 19, 0);
    this->update_string_(i);
  }
}

float SunspecComponent::string_value_(const SolarString &str, StringValue value) const {
  const sensor::Sensor *s = str.sensors[value];
  if (s == nullptr || !s->has_state())
    return NAN;
  // The energy is an accumulator; the last known total stays valid
  if (value != STRING_VALUE_ENERGY && this->stale_timeout_ms_ > 0 &&
      millis() - str.last_update[value] >= this->stale_timeout_ms_)
    return NAN;
  return s->get_state();
}

void SunspecComponent::update_string_(uint8_t index) {
  const SolarString &str = this->strings_[index];
  const uint16_t base = REG_MPPT + MPPT_HEADER_LEN + index * MPPT_STRING_LEN;
  const float voltage = this->string_value_(str, STRING_VALUE_VOLTAGE);
  const float current = this->string_value_(str, STRING_VALUE_CURRENT);
  float power = this->string_value_(str, STRING_VALUE_POWER);
  if (str.sensors[STRING_VALUE_POWER] == nullptr)
    power = voltage * current;  // NaN unless both are known
  this->set_reg_(base + 9, to_u16_sf(current, -2));
  this->set_reg_(base + 10, to_u16_sf(voltage, -1));
  this->set_reg_(base + 11, to_u16_sf(power, this->power_sf_));
  const float energy = this->string_value_(str, STRING_VALUE_ENERGY);
  if (energy >= 0.0f) {  // false for NaN
    const uint32_t wh = kwh_to_wh(energy);
    this->set_reg_(base + 12, static_cast<uint16_t>(wh >> 16));
    this->set_reg_(base + 13, static_cast<uint16_t>(wh & 0xFFFF));
  }
  this->set_reg_(base + 16, to_sf(this->string_value_(str, STRING_VALUE_TEMPERATURE), 0));
  uint16_t state = ST_OFF;
  if (!std::isnan(power))
    state = power > 5.0f ? ST_MPPT : ST_SLEEPING;
  this->set_reg_(base + 17, state);
}
#endif

// ---------- lifecycle ----------

#ifdef USE_SUNSPEC_POWER_LIMIT_NUMBER
// The number must accept 0 (0 % limit) and 110 (limit disabled). YAML validation only sees
// min_value/max_value keys; platforms can also set their bounds in code, so check the traits.
bool SunspecComponent::power_limit_number_range_ok_() const {
  auto traits = this->power_limit_number_->traits;
  return traits.get_min_value() <= 0.0f && traits.get_max_value() >= 110.0f;
}
#endif

void SunspecComponent::setup() {
#ifdef USE_SUNSPEC_POWER_LIMIT_NUMBER
  if (this->power_limit_number_ != nullptr && !this->power_limit_number_range_ok_()) {
    ESP_LOGE(TAG, "Power limit number '%s' range %.1f..%.1f must include 0 and 110 (110 disables the limit)",
             LOG_STR_ARG(this->power_limit_number_->get_log_name()), this->power_limit_number_->traits.get_min_value(),
             this->power_limit_number_->traits.get_max_value());
    this->mark_failed(LOG_STR("Power limit number range must include 0 and 110"));
    return;
  }
#endif
  // Event-driven register updates: each sensor publish patches only its own
  // register slot(s). The timestamps let check_stale_slots_() report sensors
  // that stop updating as "not implemented" instead of serving frozen data.
  const uint32_t now = millis();
  for (uint8_t slot = 0; slot < SLOT_COUNT; slot++) {
    sensor::Sensor *s = this->sensors_[slot];
    if (s == nullptr)
      continue;
    this->sensor_last_update_[slot] = now;
    s->add_on_state_callback([this, slot](float) {
      this->sensor_last_update_[slot] = millis();
      this->slot_fresh_[slot] = true;
      this->update_slot_(slot);
    });
  }

  // Initialise register bank, then seed live slots from sensors that
  // already have a state (e.g. restored values)
  this->init_static_registers_();
  for (uint8_t slot = 0; slot < SLOT_COUNT; slot++) {
    if (this->sensors_[slot] == nullptr)
      continue;
    if (this->sensors_[slot]->has_state())
      this->slot_fresh_[slot] = true;
    this->update_slot_(slot);
  }
#ifdef USE_SUNSPEC_STRINGS
  for (uint8_t i = 0; i < this->string_count_; i++) {
    for (uint8_t value = 0; value < STRING_VALUE_COUNT; value++) {
      if (this->strings_[i].sensors[value] == nullptr)
        continue;
      this->strings_[i].last_update[value] = now;
      this->strings_[i].sensors[value]->add_on_state_callback([this, i, value](float) {
        this->strings_[i].last_update[value] = millis();
        this->update_string_(i);
      });
    }
  }
#endif
#ifdef USE_SUNSPEC_FAULT
  if (this->fault_ != nullptr) {
    // Not add_on_state_callback(), which skips the first state: a fault that is there at boot
    this->fault_->add_full_state_callback(
        [this](const optional<bool> &, const optional<bool> &) { this->update_slot_(SLOT_AC_POWER); });
  }
#endif

  this->clients_ = std::make_unique<Client[]>(this->max_connections_);

  // Non-blocking TCP server; loop-monitored so incoming data wakes the main loop
  this->server_ = socket::socket_ip_loop_monitored(SOCK_STREAM, 0);
  if (this->server_ == nullptr) {
    this->mark_failed(LOG_STR("Could not create socket"));
    return;
  }

  int enable = 1;
  if (this->server_->setsockopt(SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable)) != 0)
    ESP_LOGW(TAG, "Setting SO_REUSEADDR failed: errno %d", errno);

  if (this->server_->setblocking(false) != 0) {
    this->server_ = nullptr;
    this->mark_failed(LOG_STR("Could not make socket non-blocking"));
    return;
  }

  struct sockaddr_storage addr{};
  socklen_t addr_len = socket::set_sockaddr_any(reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr), this->port_);
  if (addr_len == 0 || this->server_->bind(reinterpret_cast<struct sockaddr *>(&addr), addr_len) != 0) {
    this->server_ = nullptr;
    this->mark_failed(LOG_STR("Could not bind port (already in use?)"));
    return;
  }

  if (this->server_->listen(this->max_connections_) != 0) {
    this->server_ = nullptr;
    this->mark_failed(LOG_STR("Could not listen on socket"));
    return;
  }

  if (this->stale_timeout_ms_ > 0)
    this->set_interval(1000, [this]() { this->check_stale_slots_(); });
#ifdef USE_SUNSPEC_LIMIT_FEEDBACK
  if (this->limit_feedback_ != nullptr)
    this->set_interval(1000, [this]() { this->check_limit_feedback_(); });
#endif

  // The inverter keeps its limit across our reboot while WMaxLim_Ena starts at 0, so nobody would
  // lift it. A limit command that arrives first cancels this.
  if (this->restore_full_power_ms_.has_value()) {
    this->set_timeout(RESTORE_TIMER, *this->restore_full_power_ms_, [this]() {
      ESP_LOGI(TAG, "No limit command since boot, restoring full power");
      this->apply_power_limit_();
    });
  }

  this->publish_connected_clients_();
  this->publish_power_limit_();

  ESP_LOGI(TAG, "SunSpec Modbus TCP server listening on port %u", this->port_);
}

void SunspecComponent::dump_config() {
  ESP_LOGCONFIG(TAG,
                "SunSpec Modbus TCP:\n"
                "  Manufacturer:    %s\n"
                "  Model:           %s\n"
                "  Serial:          %s\n"
                "  Version:         %s\n"
                "  Rated Power:     %" PRIu32 " W\n"
                "  Power SF:        %d\n"
                "  Inverter Model:  %u\n"
                "  Port:            %u\n"
                "  Max Connections: %u\n"
                "  Unit Address:    %u\n"
                "  Stale Timeout:   %" PRIu32 " ms",
                this->manufacturer_, this->model_, this->serial_number_, this->version_, this->rated_power_,
                this->power_sf_, this->model_id_, this->port_, this->max_connections_, this->unit_address_,
                this->stale_timeout_ms_);
#ifdef USE_SOCKET_IPV4_ALLOW
  this->allow_.dump_config(TAG);
#endif
  LOG_SENSOR("  ", "AC Power", this->sensors_[SLOT_AC_POWER]);
  LOG_SENSOR("  ", "AC Voltage", this->sensors_[SLOT_AC_VOLTAGE]);
  LOG_SENSOR("  ", "AC Current", this->sensors_[SLOT_AC_CURRENT]);
  LOG_SENSOR("  ", "AC Current Phase A", this->sensors_[SLOT_AC_CURRENT_PHA]);
  LOG_SENSOR("  ", "AC Current Phase B", this->sensors_[SLOT_AC_CURRENT_PHB]);
  LOG_SENSOR("  ", "AC Current Phase C", this->sensors_[SLOT_AC_CURRENT_PHC]);
  LOG_SENSOR("  ", "AC Voltage Phase B", this->sensors_[SLOT_AC_VOLTAGE_PHB]);
  LOG_SENSOR("  ", "AC Voltage Phase C", this->sensors_[SLOT_AC_VOLTAGE_PHC]);
  LOG_SENSOR("  ", "AC Frequency", this->sensors_[SLOT_AC_FREQUENCY]);
  LOG_SENSOR("  ", "Temperature", this->sensors_[SLOT_TEMPERATURE]);
  LOG_SENSOR("  ", "Energy Total", this->sensors_[SLOT_ENERGY]);
  LOG_SENSOR("  ", "DC Power", this->sensors_[SLOT_DC_POWER]);
  LOG_SENSOR("  ", "DC Voltage", this->sensors_[SLOT_DC_VOLTAGE]);
  LOG_SENSOR("  ", "DC Current", this->sensors_[SLOT_DC_CURRENT]);
  LOG_SENSOR("  ", "Apparent Power", this->sensors_[SLOT_APPARENT_POWER]);
  LOG_SENSOR("  ", "Reactive Power", this->sensors_[SLOT_REACTIVE_POWER]);
  LOG_SENSOR("  ", "Power Factor", this->sensors_[SLOT_POWER_FACTOR]);
#ifdef USE_SUNSPEC_FAULT
  LOG_BINARY_SENSOR("  ", "Fault", this->fault_);
#endif
  LOG_SENSOR_WITH_DEDUP("  ", "Power Limit", this->power_limit_sensor_);
  LOG_SENSOR_WITH_DEDUP("  ", "Connected Clients", this->connected_clients_sensor_);
#ifdef USE_BINARY_SENSOR
  LOG_BINARY_SENSOR("  ", "Limiting", this->limiting_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Limit Mismatch", this->limit_mismatch_binary_sensor_);
#endif
#ifdef USE_SUNSPEC_STRINGS
  for (uint8_t i = 0; i < this->string_count_; i++) {
    ESP_LOGCONFIG(TAG, "  String %u: '%s'", i + 1, this->strings_[i].name);
    for (auto *s : this->strings_[i].sensors) {
      LOG_SENSOR("    ", "Sensor", s);
    }
  }
#endif
#ifdef USE_SUNSPEC_LIMIT_FEEDBACK
  LOG_SENSOR("  ", "Power Limit Feedback", this->limit_feedback_);
#endif
  if (this->default_revert_ms_ != 0)
    ESP_LOGCONFIG(TAG, "  Default revert timeout: %" PRIu32 " s", this->default_revert_ms_ / 1000);
  if (this->restore_full_power_ms_.has_value())
    ESP_LOGCONFIG(TAG, "  Restore full power after: %" PRIu32 " s", *this->restore_full_power_ms_ / 1000);

  bool write_back = false;
#ifdef USE_SUNSPEC_POWER_LIMIT_NUMBER
  if (this->power_limit_number_ != nullptr) {
    ESP_LOGCONFIG(TAG, "  Power limit write-back: number '%s'", LOG_STR_ARG(this->power_limit_number_->get_log_name()));
    write_back = true;
  }
#endif
#ifdef USE_SUNSPEC_MODBUS_CONTROLLER
  if (this->controller_ != nullptr) {
    ESP_LOGCONFIG(TAG, "  Power limit write-back: Modbus register %u (%% x %u)", this->power_limit_register_,
                  this->power_limit_multiply_);
    write_back = true;
  }
#endif
  if (!write_back)
    ESP_LOGCONFIG(TAG, "  Power limit write-back: on_power_limit automations only");
}

void SunspecComponent::loop() {
  if (this->server_ == nullptr)
    return;

  const uint32_t now = App.get_loop_component_start_time();

  // WMaxLimPct_RvrtTms expired without a new limit command: fall back to full power
  if (this->revert_after_ms_ != 0 && now - this->revert_start_ms_ >= this->revert_after_ms_) {
    ESP_LOGI(TAG, "Power limit revert timeout (%" PRIu32 " s) expired, disabling limit", this->revert_after_ms_ / 1000);
    this->revert_after_ms_ = 0;
    this->set_reg_(REG_WMAXLIM_ENA, 0);
    this->apply_power_limit_();
  }

  if (this->server_->ready())
    this->accept_clients_(now);

  for (uint8_t i = 0; i < this->max_connections_; i++) {
    Client &c = this->clients_[i];
    if (c.sock != nullptr)
      this->process_client_(c, now);
  }
}

// Drains all pending connections, as the ready() contract requires
void SunspecComponent::accept_clients_(uint32_t now) {
  while (true) {
    struct sockaddr_storage addr{};
    socklen_t addr_len = sizeof(addr);
    auto sock = this->server_->accept_loop_monitored(reinterpret_cast<struct sockaddr *>(&addr), &addr_len);
    if (sock == nullptr)
      return;
#ifdef USE_SOCKET_IPV4_ALLOW
    if (!this->allow_.admit(reinterpret_cast<const struct sockaddr *>(&addr), addr_len, TAG, now))
      continue;  // dropping the socket closes the connection
#endif

    char peer[socket::SOCKADDR_STR_LEN];
    sock->getpeername_to(peer);

    // Find a free slot within the configured connection limit
    Client *slot = nullptr;
    for (uint8_t i = 0; i < this->max_connections_; i++) {
      if (this->clients_[i].sock == nullptr) {
        slot = &this->clients_[i];
        break;
      }
    }
    if (slot == nullptr) {
      ESP_LOGW(TAG, "Max clients (%u) reached, rejecting %s", this->max_connections_, peer);
      continue;  // dropping the socket closes the connection
    }
    if (sock->setblocking(false) != 0) {
      ESP_LOGW(TAG, "Could not make client %s non-blocking: errno %d", peer, errno);
      continue;
    }
    // Small responses to poll requests should not wait for Nagle
    int enable = 1;
    if (sock->setsockopt(IPPROTO_TCP, TCP_NODELAY, &enable, sizeof(enable)) != 0)
      ESP_LOGD(TAG, "Setting TCP_NODELAY for %s failed: errno %d", peer, errno);
    if (sock->setsockopt(SOL_SOCKET, SO_KEEPALIVE, &enable, sizeof(enable)) != 0)
      ESP_LOGD(TAG, "Setting SO_KEEPALIVE for %s failed: errno %d", peer, errno);

    slot->sock = std::move(sock);
    slot->buf_len = 0;
    slot->last_recv_ms = now;
    ESP_LOGD(TAG, "Client %u connected from %s", this->client_index_(*slot), peer);
    this->publish_connected_clients_();
  }
}

void SunspecComponent::close_client_(Client &c) {
  if (c.sock == nullptr)
    return;
  ESP_LOGD(TAG, "Closing client %u", this->client_index_(c));
  c.sock = nullptr;
  c.buf_len = 0;
  this->publish_connected_clients_();
}

void SunspecComponent::publish_connected_clients_() {
  uint8_t count = 0;
  for (uint8_t i = 0; i < this->max_connections_; i++) {
    if (this->clients_[i].sock != nullptr)
      count++;
  }
  this->connected_clients_sensor_.publish_state_if_not_dup(count);
}

// ---------- sensor updates (event-driven) ----------

void SunspecComponent::update_slot_(uint8_t slot) {
  switch (slot) {
    case SLOT_AC_POWER: {
      float pwr = this->fresh_state_(SLOT_AC_POWER);
      this->set_reg_(40084, to_sf(pwr, this->power_sf_));
      // Inverter state: no fresh power data -> Off; fault; producing -> MPPT; else Sleeping
      uint16_t st = ST_OFF;
      if (!std::isnan(pwr))
        st = (pwr > 5.0f) ? ST_MPPT : ST_SLEEPING;
#ifdef USE_SUNSPEC_FAULT
      if (st != ST_OFF && this->fault_ != nullptr && this->fault_->has_state() && this->fault_->state)
        st = ST_FAULT;
#endif
      this->set_reg_(40108, st);
      // Derived current depends on power
      if (this->sensors_[SLOT_AC_CURRENT] == nullptr && this->model_id_ == 101)
        this->update_slot_(SLOT_AC_CURRENT);
      break;
    }
    case SLOT_AC_VOLTAGE: {
      // AC voltage phase A (SF=-1): value x 10
      this->set_reg_(40080, to_u16_sf(this->fresh_state_(SLOT_AC_VOLTAGE), -1));
      // Derived current depends on voltage
      if (this->sensors_[SLOT_AC_CURRENT] == nullptr && this->model_id_ == 101)
        this->update_slot_(SLOT_AC_CURRENT);
      break;
    }
    case SLOT_AC_CURRENT: {
      // Total AC current (SF=-2). Single phase without a current sensor derives
      // it from power / voltage (assuming unity power factor).
      float curr = this->fresh_state_(SLOT_AC_CURRENT);
      if (this->sensors_[SLOT_AC_CURRENT] == nullptr && this->model_id_ == 101) {
        float pwr = this->fresh_state_(SLOT_AC_POWER);
        float volt = this->fresh_state_(SLOT_AC_VOLTAGE);
        if (!std::isnan(pwr) && !std::isnan(volt) && volt > 1.0f)
          curr = pwr / volt;
      }
      uint16_t raw = to_u16_sf(curr, -2);
      this->set_reg_(40072, raw);  // A (total)
      if (this->model_id_ == 101)
        this->set_reg_(40073, raw);  // AphA mirrors total
      break;
    }
    case SLOT_AC_CURRENT_PHA:
      this->set_reg_(40073, to_u16_sf(this->fresh_state_(slot), -2));
      break;
    case SLOT_AC_CURRENT_PHB:
      this->set_reg_(40074, to_u16_sf(this->fresh_state_(slot), -2));
      break;
    case SLOT_AC_CURRENT_PHC:
      this->set_reg_(40075, to_u16_sf(this->fresh_state_(slot), -2));
      break;
    case SLOT_AC_VOLTAGE_PHB:
      this->set_reg_(40081, to_u16_sf(this->fresh_state_(slot), -1));
      break;
    case SLOT_AC_VOLTAGE_PHC:
      this->set_reg_(40082, to_u16_sf(this->fresh_state_(slot), -1));
      break;
    case SLOT_AC_FREQUENCY:
      // AC frequency (SF=-2): value x 100
      this->set_reg_(40086, to_u16_sf(this->fresh_state_(slot), -2));
      break;
    case SLOT_TEMPERATURE:
      // Temperature (SF=-1): value x 10
      this->set_reg_(40103, to_sf(this->fresh_state_(slot), -1));
      break;
    case SLOT_ENERGY: {
      // Energy (acc32, SF=0, sensor reports kWh). Accumulators keep their last
      // known total when the sensor goes stale, so bypass the staleness check.
      sensor::Sensor *energy = this->sensors_[SLOT_ENERGY];
      if (energy != nullptr && energy->has_state()) {
        float e = energy->get_state();
        if (!std::isnan(e) && e >= 0) {
          const uint32_t wh = kwh_to_wh(e);
          this->set_reg_(40094, static_cast<uint16_t>(wh >> 16));
          this->set_reg_(40095, static_cast<uint16_t>(wh & 0xFFFF));
        }
      }
      break;
    }
    case SLOT_DC_POWER:
      if (this->sensors_[slot] != nullptr)
        this->set_reg_(40101, to_sf(this->fresh_state_(slot), this->power_sf_));
      break;
    case SLOT_DC_VOLTAGE:
      if (this->sensors_[slot] != nullptr)
        this->set_reg_(40099, to_u16_sf(this->fresh_state_(slot), -1));
      break;
    case SLOT_DC_CURRENT:
      if (this->sensors_[slot] != nullptr)
        this->set_reg_(40097, to_u16_sf(this->fresh_state_(slot), -2));
      break;
    case SLOT_APPARENT_POWER:
      this->set_reg_(40088, to_sf(this->fresh_state_(slot), this->power_sf_));
      break;
    case SLOT_REACTIVE_POWER:
      this->set_reg_(40090, to_sf(this->fresh_state_(slot), this->power_sf_));
      break;
    case SLOT_POWER_FACTOR:
      // PF is in percent (SF=-2), the sensor reports -1 to 1
      this->set_reg_(40092, to_sf(this->fresh_state_(slot) * 100.0f, -2));
      break;
    default:
      break;
  }
}

void SunspecComponent::check_stale_slots_() {
  const uint32_t now = millis();
  for (uint8_t slot = 0; slot < SLOT_COUNT; slot++) {
    // Energy is an accumulator; the last known total stays valid
    if (this->sensors_[slot] == nullptr || slot == SLOT_ENERGY)
      continue;
    if (!this->slot_fresh_[slot])
      continue;
    if (now - this->sensor_last_update_[slot] < this->stale_timeout_ms_)
      continue;

    this->slot_fresh_[slot] = false;
    this->update_slot_(slot);  // fresh_state_() now returns NaN -> "not implemented"
    ESP_LOGW(TAG, "Sensor '%s' has not updated for %" PRIu32 " ms; reporting as not implemented",
             LOG_STR_ARG(this->sensors_[slot]->get_log_name()), this->stale_timeout_ms_);
  }
#ifdef USE_SUNSPEC_STRINGS
  for (uint8_t i = 0; i < this->string_count_; i++)
    this->update_string_(i);
#endif
}

// ---------- TCP framing ----------

void SunspecComponent::process_client_(Client &c, uint32_t now) {
  if (now - c.last_recv_ms > IDLE_TIMEOUT_MS) {
    ESP_LOGD(TAG, "Client %u idle timeout", this->client_index_(c));
    this->close_client_(c);
    return;
  }
  if (!c.sock->ready())
    return;

  // ready() contract: keep reading until the socket would block
  while (true) {
    ssize_t n = c.sock->read(c.buf + c.buf_len, MAX_BUF - c.buf_len);
    if (n == 0) {
      this->close_client_(c);
      return;
    }
    if (n < 0) {
      if (errno != EAGAIN && errno != EWOULDBLOCK)
        this->close_client_(c);
      return;
    }
    c.buf_len += static_cast<uint16_t>(n);
    c.last_recv_ms = now;

    this->process_frames_(c);
    if (c.sock == nullptr)
      return;
  }
}

void SunspecComponent::process_frames_(Client &c) {
  while (c.buf_len >= 6) {
    uint16_t proto_id = encode_uint16(c.buf[2], c.buf[3]);
    uint16_t pdu_length = encode_uint16(c.buf[4], c.buf[5]);  // bytes after 6-byte MBAP header

    if (proto_id != 0x0000) {
      ESP_LOGD(TAG, "Invalid protocol ID %04X, closing", proto_id);
      this->close_client_(c);
      return;
    }

    // pdu_length must include at least unit-id + function-code bytes
    if (pdu_length < 2) {
      ESP_LOGD(TAG, "PDU length %u too short, closing", pdu_length);
      this->close_client_(c);
      return;
    }

    uint16_t frame_len = 6 + pdu_length;
    if (frame_len > MAX_BUF) {
      ESP_LOGD(TAG, "Frame too large (%u bytes), closing", frame_len);
      this->close_client_(c);
      return;
    }

    if (c.buf_len < frame_len)
      break;  // incomplete frame, wait for more data

    this->handle_frame_(c, frame_len);
    if (c.sock == nullptr)
      return;  // handler closed the connection

    c.buf_len -= frame_len;
    if (c.buf_len > 0)
      memmove(c.buf, c.buf + frame_len, c.buf_len);
  }

  // Buffer full with no complete frame extractable: the client is sending garbage
  if (c.buf_len >= MAX_BUF) {
    ESP_LOGD(TAG, "Client %u buffer overflow, closing", this->client_index_(c));
    this->close_client_(c);
  }
}

void SunspecComponent::handle_frame_(Client &c, uint16_t frame_len) {
  uint16_t txid = encode_uint16(c.buf[0], c.buf[1]);
  uint8_t uid = c.buf[6];
  uint8_t fc = c.buf[7];

  // Serve any unit ID: SunSpec clients probe at various unit IDs during
  // discovery (e.g. Victron scans IDs other than 1), and as a single-device
  // bridge there is nothing else a request could be routed to. The response
  // echoes the request's unit ID; the configured address is only reported in
  // the Model 1 DA register.
  if (uid != this->unit_address_ && uid != 0xFF) {
    ESP_LOGVV(TAG, "Serving request for unit %u (configured: %u)", uid, this->unit_address_);
  }

  if (fc == 0x03 || fc == 0x04) {
    // FC03/FC04: Read Holding / Input Registers (same register bank)
    if (frame_len < 12) {
      this->send_exception_(c, txid, uid, fc, 0x03);
      return;
    }
    uint16_t start = encode_uint16(c.buf[8], c.buf[9]);
    uint16_t count = encode_uint16(c.buf[10], c.buf[11]);

    if (count == 0 || count > 125) {
      this->send_exception_(c, txid, uid, fc, 0x03);
      return;
    }
    if (start < BASE_ADDR || static_cast<uint32_t>(start) + count > BASE_ADDR + this->reg_count_) {
      this->send_exception_(c, txid, uid, fc, 0x02);
      return;
    }

    // Max count is 125 registers → 2 + 250 = 252 bytes
    uint8_t pdu[2 + 125 * 2];
    pdu[0] = fc;
    pdu[1] = static_cast<uint8_t>(count * 2);
    uint16_t idx = start - BASE_ADDR;
    for (uint16_t i = 0; i < count; i++)
      put_be16(&pdu[2 + i * 2], this->registers_[idx + i]);
    this->send_response_(c, txid, uid, pdu, 2 + count * 2);

  } else if (fc == 0x06) {
    // FC06: Write Single Register
    if (frame_len < 12) {
      this->send_exception_(c, txid, uid, fc, 0x03);
      return;
    }
    uint16_t addr = encode_uint16(c.buf[8], c.buf[9]);
    uint16_t val = encode_uint16(c.buf[10], c.buf[11]);

    if (addr < WRITABLE_FIRST || addr > WRITABLE_LAST) {
      this->send_exception_(c, txid, uid, fc, 0x02);
      return;
    }
    if (!is_valid_control_value(addr, val)) {
      this->send_exception_(c, txid, uid, fc, 0x03);
      return;
    }
    this->set_reg_(addr, val);
    if (is_limit_register(addr))
      this->on_limit_command_();

    // Echo back per Modbus spec
    uint8_t pdu[5] = {fc, c.buf[8], c.buf[9], c.buf[10], c.buf[11]};
    this->send_response_(c, txid, uid, pdu, sizeof(pdu));

  } else if (fc == 0x10) {
    // FC16: Write Multiple Registers
    if (frame_len < 13) {
      this->send_exception_(c, txid, uid, fc, 0x03);
      return;
    }
    uint16_t start = encode_uint16(c.buf[8], c.buf[9]);
    uint16_t count = encode_uint16(c.buf[10], c.buf[11]);
    uint8_t byte_count = c.buf[12];

    if (count == 0 || count > 123 || byte_count != count * 2 || frame_len < 13 + byte_count) {
      this->send_exception_(c, txid, uid, fc, 0x03);
      return;
    }
    if (start < WRITABLE_FIRST || start + count - 1 > WRITABLE_LAST) {
      this->send_exception_(c, txid, uid, fc, 0x02);
      return;
    }
    // Validate every value before writing any, so a rejected request changes nothing
    for (uint16_t i = 0; i < count; i++) {
      uint16_t val = encode_uint16(c.buf[13 + i * 2], c.buf[14 + i * 2]);
      if (!is_valid_control_value(start + i, val)) {
        this->send_exception_(c, txid, uid, fc, 0x03);
        return;
      }
    }

    bool limit_changed = false;
    for (uint16_t i = 0; i < count; i++) {
      uint16_t addr = start + i;
      this->set_reg_(addr, encode_uint16(c.buf[13 + i * 2], c.buf[14 + i * 2]));
      limit_changed |= is_limit_register(addr);
    }
    if (limit_changed)
      this->on_limit_command_();

    uint8_t pdu[5] = {fc, c.buf[8], c.buf[9], c.buf[10], c.buf[11]};
    this->send_response_(c, txid, uid, pdu, sizeof(pdu));

  } else {
    this->send_exception_(c, txid, uid, fc, 0x01);  // Illegal Function
  }
}

void SunspecComponent::send_response_(Client &c, uint16_t txid, uint8_t uid, const uint8_t *pdu, uint16_t pdu_len) {
  // Max frame: 7-byte MBAP header + up to 252-byte PDU = 259 bytes
  // MBAP header: transaction ID, protocol ID 0, length (unit ID + PDU), unit ID
  uint8_t frame[7 + 2 + 125 * 2];
  put_be16(&frame[0], txid);
  put_be16(&frame[2], 0x0000);
  put_be16(&frame[4], 1 + pdu_len);
  frame[6] = uid;
  memcpy(frame + 7, pdu, pdu_len);
  const ssize_t total = 7 + pdu_len;
  ssize_t sent = c.sock->write(frame, total);
  // Send buffer full (nothing written): drop this response rather than block the main
  // loop; the client retries after its own timeout
  if (sent == 0 || (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))) {
    ESP_LOGD(TAG, "Client %u send buffer full, response dropped", this->client_index_(c));
    return;
  }
  if (sent != total) {
    ESP_LOGW(TAG, "Client %u write failed (expected=%d, got=%d), closing", this->client_index_(c),
             static_cast<int>(total), static_cast<int>(sent));
    this->close_client_(c);
  }
}

void SunspecComponent::send_exception_(Client &c, uint16_t txid, uint8_t uid, uint8_t fc, uint8_t code) {
  uint8_t pdu[2] = {static_cast<uint8_t>(fc | 0x80), code};
  this->send_response_(c, txid, uid, pdu, 2);
}

// ---------- power limit ----------

void SunspecComponent::on_limit_command_() {
  this->cancel_timeout(RESTORE_TIMER);
  // WMaxLimPct_RvrtTms (seconds; 0 = no revert, "not implemented" = never written, use the default):
  // every limit command restarts the timer, so the limit lapses only when commands stop arriving
  const uint16_t rvrt_s = this->get_reg_(REG_WMAXLIMPCT_RVRTTMS);
  this->revert_start_ms_ = App.get_loop_component_start_time();
  this->revert_after_ms_ = 0;  // no revert
  if (this->get_power_limit_enabled())
    this->revert_after_ms_ = rvrt_s == NI_UINT16 ? this->default_revert_ms_ : rvrt_s * 1000u;
  this->apply_power_limit_();
}

void SunspecComponent::apply_power_limit_() {
  const bool enabled = this->get_power_limit_enabled();
  const float pct = this->get_power_limit_pct();
  this->publish_power_limit_();
  this->power_limit_callback_.call(pct, enabled);
  this->forward_power_limit_();
}

void SunspecComponent::publish_power_limit_() {
  const bool enabled = this->get_power_limit_enabled();
  this->power_limit_sensor_.publish_state_if_not_dup(enabled ? this->get_power_limit_pct() : 100.0f);
#ifdef USE_BINARY_SENSOR
  PUBLISH_STATE(this->limiting_binary_sensor_, enabled && this->get_reg_(REG_WMAXLIMPCT) < WMAXLIMPCT_MAX);
#endif
}

void SunspecComponent::forward_power_limit_() {
  const bool enabled = this->get_power_limit_enabled();
  const float pct = this->get_power_limit_pct();
  // Energy managers re-send the same limit every few seconds; forward only changes (plus a
  // periodic refresh) so the inverter bus isn't flooded and EEPROM-backed limits aren't worn
  const uint32_t limit = enabled ? this->get_reg_(REG_WMAXLIMPCT) : LIMIT_DISABLED;
  const uint32_t now = App.get_loop_component_start_time();
#ifdef USE_SUNSPEC_LIMIT_FEEDBACK
  if (limit != this->requested_limit_) {
    this->requested_limit_ = limit;
    this->requested_at_ms_ = now;
  }
#endif
  if (limit == this->applied_limit_ && now - this->applied_at_ms_ < LIMIT_REFRESH_MS) {
    ESP_LOGV(TAG, "Power limit unchanged, not forwarding");
    return;
  }
  if (limit != this->applied_limit_) {
    if (enabled) {
      ESP_LOGI(TAG, "Power limit: %.2f%%", pct);
    } else {
      ESP_LOGI(TAG, "Power limit disabled (full power)");
    }
  }
  this->applied_limit_ = limit;
  this->applied_at_ms_ = now;

#ifdef USE_SUNSPEC_POWER_LIMIT_NUMBER
  if (this->power_limit_number_ != nullptr) {
    // Route through the number entity: 0–100 = limit %, 110 = unlimited. Config validation
    // (POWER_LIMIT_NUMBER_DISABLED in __init__.py) makes sure the number's range accepts both
    auto call = this->power_limit_number_->make_call();
    call.set_value(enabled ? pct : 110.0f);
    call.perform();
    return;
  }
#endif
#ifdef USE_SUNSPEC_MODBUS_CONTROLLER
  if (this->controller_ != nullptr) {
    this->cancel_timeout(LIMIT_RETRY_TIMER);
    // Direct Modbus register write; 100 % restores full power
    const auto write_val =
        static_cast<uint16_t>(std::lround((enabled ? pct : 100.0f) * static_cast<float>(this->power_limit_multiply_)));
    if (!this->limit_writer_.write_single_register(this->power_limit_register_, write_val))
      this->on_limit_write_failed_("refused by the Modbus bus (queue full?)");
    return;
  }
#endif
  // Trigger-only setups are valid; on_power_limit automations were already fired above
}

#ifdef USE_SUNSPEC_LIMIT_FEEDBACK
// Compares the limit the inverter reports with the requested one, once it had time to take it over.
void SunspecComponent::check_limit_feedback_() {
  if (this->requested_limit_ == LIMIT_UNKNOWN || !this->limit_feedback_->has_state() ||
      millis() - this->requested_at_ms_ < this->limit_feedback_delay_ms_)
    return;
  const float reported = this->limit_feedback_->get_state();
  if (std::isnan(reported))
    return;  // inverter offline
  const float requested = this->requested_limit_ == LIMIT_DISABLED ? 100.0f : this->requested_limit_ * 0.01f;
  // Inverters report 100 or more (Solis: 110) for full power
  const bool mismatch = std::fabs(std::min(reported, 100.0f) - requested) > LIMIT_TOLERANCE;
#ifdef USE_BINARY_SENSOR
  PUBLISH_STATE(this->limit_mismatch_binary_sensor_, mismatch);
#endif
  if (mismatch == this->limit_mismatch_)
    return;
  this->limit_mismatch_ = mismatch;
  if (mismatch) {
    ESP_LOGW(TAG, "Inverter reports a power limit of %.2f%%, requested: %.2f%%", reported, requested);
    this->status_set_warning(LOG_STR("Inverter uses another power limit"));
  } else {
    ESP_LOGI(TAG, "Inverter reports the requested power limit");
    this->status_clear_warning();
  }
}
#endif

#ifdef USE_SUNSPEC_MODBUS_CONTROLLER
void SunspecComponent::on_limit_write_failed_(const char *reason) {
  this->limit_retry_delay_ms_ =
      this->limit_retry_delay_ms_ == 0 ? LIMIT_RETRY_MS : std::min(this->limit_retry_delay_ms_ * 2, LIMIT_REFRESH_MS);
  ESP_LOGW(TAG, "Power limit write to register %u %s; retrying in %" PRIu32 " s", this->power_limit_register_, reason,
           this->limit_retry_delay_ms_ / 1000);
  this->applied_limit_ = LIMIT_UNKNOWN;
  // Not left to the next limit command: after a revert timeout there may be none, and the inverter
  // would stay limited
  this->set_timeout(LIMIT_RETRY_TIMER, this->limit_retry_delay_ms_, [this]() { this->forward_power_limit_(); });
}

void SunspecComponent::LimitWriter::on_response(std::span<const uint8_t> request_pdu,
                                                std::span<const uint8_t> response_pdu) {
  this->component_->limit_retry_delay_ms_ = 0;
}

void SunspecComponent::LimitWriter::on_error(std::span<const uint8_t> request_pdu,
                                             modbus::ExceptionCode exception_code) {
  this->component_->on_limit_write_failed_("was rejected by the inverter");
}

bool SunspecComponent::LimitWriter::on_no_response(std::span<const uint8_t> request_pdu) {
  this->component_->on_limit_write_failed_("got no response");
  return false;  // no immediate retry by the hub; on_limit_write_failed_() scheduled one
}

void SunspecComponent::LimitWriter::on_not_sent(std::span<const uint8_t> request_pdu) {
  this->component_->on_limit_write_failed_("was dropped before sending");
}
#endif

}  // namespace esphome::sunspec

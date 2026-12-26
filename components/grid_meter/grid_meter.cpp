#include "grid_meter.h"

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cmath>
#include <cstring>
#include <iterator>

#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace esphome::grid_meter {

ESPHOME_LOG_TAG(TAG, "grid_meter");

// ---------- static helpers ----------

// Write signed int32 as two little-endian uint16 registers (Reg_s32l: low word at idx)
void GridMeterComponent::write_int32(uint16_t *regs, uint8_t idx, int32_t val) {
  regs[idx] = static_cast<uint16_t>(static_cast<uint32_t>(val) & 0xFFFF);   // low word first
  regs[idx + 1] = static_cast<uint16_t>(static_cast<uint32_t>(val) >> 16);  // high word second
}

// Sparse lookup for EM24 registers. Returns 0 for any unknown or unimplemented address.
uint16_t GridMeterComponent::get_register_(uint16_t addr) const {
  if (addr < REG_COUNT)
    return this->registers_[addr];
  if (addr == 0x0302)
    return 0x0100;  // HW version 1.0.0
  if (addr == 0x0304)
    return 0x0100;  // FW version 1.0.0
  if (addr == 0x1002)
    return this->phase_config_;  // PhaseConfig: 0 = 3P.n, 3 = 1P
  if (addr == 0xa000)
    return 7;  // Application = H mode
  if (addr == 0xa100)
    return 2;  // SwitchPos = '1' (active kWh, both directions)
  if (addr >= SERIAL_REG_BASE && addr < SERIAL_REG_BASE + SERIAL_REG_COUNT)
    return this->serial_regs_[addr - SERIAL_REG_BASE];
  return 0;
}

void GridMeterComponent::set_serial_number(const char *serial) {
  // Reg_text: 2 ASCII chars per register, first char in the high byte; null-padded
  size_t len = strnlen(serial, SERIAL_REG_COUNT * 2);
  for (uint8_t i = 0; i < SERIAL_REG_COUNT; i++) {
    uint8_t hi = (i * 2u < len) ? static_cast<uint8_t>(serial[i * 2]) : 0;
    uint8_t lo = (i * 2u + 1 < len) ? static_cast<uint8_t>(serial[i * 2 + 1]) : 0;
    this->serial_regs_[i] = encode_uint16(hi, lo);
  }
}

// ---------- lifecycle ----------

void GridMeterComponent::setup() {
  // Register bank is zero-initialised at construction; set constant fields
  this->registers_[0x000B] = DEVICE_ID_EM24;  // Model ID register (probed by carlo_gavazzi.py)
  this->registers_[0x0033] = 500;             // Frequency: 50.0 Hz (Reg_u16, ÷10 Hz) until a sensor reports it

  // 3-phase emulation when L2/L3 sensors are configured (0 = 3P.n), else single phase (3 = 1P)
  bool three_phase = this->power_import_[1] != nullptr || this->power_import_[2] != nullptr;
  this->phase_config_ = three_phase ? 0 : 3;

  // Rebuild registers only when a sensor pushes a new state; power publishes also feed the watchdog
  auto mark_dirty = [this](float) { this->registers_dirty_ = true; };
  for (uint8_t ph = 0; ph < NUM_PHASES; ph++) {
    for (auto *s : {this->voltage_[ph], this->current_[ph]}) {
      if (s != nullptr)
        s->add_on_state_callback(mark_dirty);
    }
    for (auto *s : {this->power_import_[ph], this->power_export_[ph]}) {
      if (s != nullptr)
        s->add_on_state_callback([this, ph](float) { this->on_power_state_(ph); });
    }
  }
  for (auto *s : {this->energy_import_t1_, this->energy_import_t2_, this->energy_export_t1_, this->energy_export_t2_})
    s->add_on_state_callback(mark_dirty);
  if (this->frequency_ != nullptr)
    this->frequency_->add_on_state_callback(mark_dirty);

  // Sensors may have published before this setup ran; callbacks only see later publishes
  for (uint8_t ph = 0; ph < NUM_PHASES; ph++) {
    if (this->power_import_[ph] != nullptr && this->power_export_[ph] != nullptr)
      this->on_power_state_(ph);
  }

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

  if (this->server_->listen(MAX_CLIENTS) != 0) {
    this->server_ = nullptr;
    this->mark_failed(LOG_STR("Could not listen on socket"));
    return;
  }

  // Refuse service until the first valid power reading instead of serving zeros
  this->stale_ = this->data_timeout_ms_ != 0;
  if (this->stale_)
    this->status_set_warning(LOG_STR("Waiting for valid power data"));

  ESP_LOGI(TAG, "Modbus TCP server listening on port %u (EM24 emulation, %s)", this->port_,
           three_phase ? "3-phase" : "single phase");
}

// A power publish of a phase whose import and export are both valid restarts that phase's watchdog
void GridMeterComponent::on_power_state_(uint8_t phase) {
  this->registers_dirty_ = true;
  if (std::isnan(this->power_import_[phase]->get_state()) || std::isnan(this->power_export_[phase]->get_state()))
    return;
  this->last_valid_power_ms_[phase] = App.get_loop_component_start_time();
  this->has_valid_power_[phase] = true;
}

bool GridMeterComponent::is_data_stale_(uint32_t now) const {
  if (this->data_timeout_ms_ == 0)
    return false;
  for (uint8_t ph = 0; ph < NUM_PHASES; ph++) {
    if (this->power_import_[ph] == nullptr)
      continue;
    if (!this->has_valid_power_[ph] || now - this->last_valid_power_ms_[ph] > this->data_timeout_ms_)
      return true;
  }
  return false;
}

#ifdef USE_BINARY_SENSOR
/// Every configured phase has a power reading right now
bool GridMeterComponent::has_power_readings_() const {
  for (uint8_t ph = 0; ph < NUM_PHASES; ph++) {
    if (this->power_import_[ph] == nullptr)
      continue;
    if (std::isnan(this->power_import_[ph]->get_state()) || std::isnan(this->power_export_[ph]->get_state()))
      return false;
  }
  return true;
}

void GridMeterComponent::publish_status_(bool data_valid) {
  const bool connected = std::any_of(std::begin(this->clients_), std::end(this->clients_),
                                     [](const Client &c) { return c.sock != nullptr; });
  if (this->client_connected_dedup_.next(connected))
    PUBLISH_STATE(this->client_connected_binary_sensor_, connected);
  if (this->data_valid_dedup_.next(data_valid))
    PUBLISH_STATE(this->data_valid_binary_sensor_, data_valid);
}
#endif

void GridMeterComponent::loop() {
  if (this->server_ == nullptr)
    return;

  const uint32_t now = App.get_loop_component_start_time();

  if (this->registers_dirty_) {
    this->refresh_sensors_();
    this->registers_dirty_ = false;
  }

  // Stale-data watchdog: refuse Modbus service so the Cerbo marks the meter offline
  // instead of acting on placeholder or frozen values
  if (this->is_data_stale_(now)) {
    if (!this->stale_) {
      ESP_LOGW(TAG, "No valid power reading for %" PRIu32 " ms, suspending Modbus service", this->data_timeout_ms_);
      this->status_set_warning(LOG_STR("No valid power data"));
      this->stale_ = true;
    }
    for (auto &c : this->clients_)
      this->close_client_(c);
    if (this->server_->ready())
      this->accept_clients_(true, now);
#ifdef USE_BINARY_SENSOR
    this->publish_status_(false);
#endif
    return;
  }
  if (this->stale_) {
    ESP_LOGI(TAG, "Valid power data received, Modbus service active");
    this->status_clear_warning();
    this->stale_ = false;
  }

  if (this->server_->ready())
    this->accept_clients_(false, now);

  for (auto &c : this->clients_) {
    if (c.sock != nullptr)
      this->process_client_(c, now);
  }
#ifdef USE_BINARY_SENSOR
  // Without the watchdog, service goes on with missing readings
  this->publish_status_(this->data_timeout_ms_ != 0 || this->has_power_readings_());
#endif
}

void GridMeterComponent::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Grid Meter (EM24 emulation over Modbus TCP):\n"
                "  Port: %u\n"
                "  Phase config: %s\n"
                "  Data timeout: %" PRIu32 " ms",
                this->port_, this->phase_config_ == 0 ? "3P.n" : "1P", this->data_timeout_ms_);
#ifdef USE_SOCKET_IPV4_ALLOW
  this->allow_.dump_config(TAG);
#endif
  if (this->serial_regs_[0] != 0) {
    char serial[SERIAL_REG_COUNT * 2 + 1]{};
    for (uint8_t i = 0; i < SERIAL_REG_COUNT; i++) {
      serial[i * 2] = static_cast<char>(this->serial_regs_[i] >> 8);
      serial[i * 2 + 1] = static_cast<char>(this->serial_regs_[i] & 0xFF);
    }
    ESP_LOGCONFIG(TAG, "  Serial number: %s", serial);
  }
  static constexpr const char *PHASE_NAMES[NUM_PHASES] = {"L1", "L2", "L3"};
  for (uint8_t ph = 0; ph < NUM_PHASES; ph++) {
    if (this->power_import_[ph] == nullptr)
      continue;
    ESP_LOGCONFIG(TAG, "  Phase %s:", PHASE_NAMES[ph]);
    LOG_SENSOR("    ", "Power Import", this->power_import_[ph]);
    LOG_SENSOR("    ", "Power Export", this->power_export_[ph]);
    LOG_SENSOR("    ", "Voltage", this->voltage_[ph]);
    LOG_SENSOR("    ", "Current", this->current_[ph]);
  }
  LOG_SENSOR("  ", "Energy Import T1", this->energy_import_t1_);
  LOG_SENSOR("  ", "Energy Import T2", this->energy_import_t2_);
  LOG_SENSOR("  ", "Energy Export T1", this->energy_export_t1_);
  LOG_SENSOR("  ", "Energy Export T2", this->energy_export_t2_);
  LOG_SENSOR("  ", "Frequency", this->frequency_);
#ifdef USE_BINARY_SENSOR
  LOG_BINARY_SENSOR("  ", "Client Connected", this->client_connected_binary_sensor_);
  LOG_BINARY_SENSOR("  ", "Data Valid", this->data_valid_binary_sensor_);
#endif
}

// ---------- sensor refresh ----------

// Per-phase registers, offset 2*(phase) from the L1 base:
//   Voltage (Reg_s32l, ÷10 V)   at 0x0000  -- hold last good on NaN
//   Current (Reg_s32l, ÷1000 A) at 0x000C  -- hold last good on NaN, always positive magnitude
//   Power   (Reg_s32l, ÷10 W)   at 0x0012  -- positive = import, negative = export; zero on NaN
int32_t GridMeterComponent::refresh_phase_(uint8_t phase) {
  const uint8_t off = 2 * phase;

  if (this->voltage_[phase] != nullptr) {
    float v = this->voltage_[phase]->get_state();
    if (!std::isnan(v))
      write_int32(this->voltage_shadow_[phase], 0, static_cast<int32_t>(std::lround(v * 10.0f)));
    this->registers_[0x0000 + off] = this->voltage_shadow_[phase][0];
    this->registers_[0x0001 + off] = this->voltage_shadow_[phase][1];
  }

  if (this->current_[phase] != nullptr) {
    float i = this->current_[phase]->get_state();
    if (!std::isnan(i))
      write_int32(this->current_shadow_[phase], 0, static_cast<int32_t>(std::lround(std::abs(i) * 1000.0f)));
    this->registers_[0x000C + off] = this->current_shadow_[phase][0];
    this->registers_[0x000D + off] = this->current_shadow_[phase][1];
  }

  int32_t pwr_raw = 0;
  if (this->power_import_[phase] != nullptr && this->power_export_[phase] != nullptr) {
    float imp = this->power_import_[phase]->get_state();
    float exp_pwr = this->power_export_[phase]->get_state();
    if (!std::isnan(imp) && !std::isnan(exp_pwr)) {
      float net = imp - exp_pwr;
      pwr_raw = static_cast<int32_t>(std::lround(net * 10.0f));
    }
  }
  write_int32(this->registers_, 0x12 + off, pwr_raw);
  return pwr_raw;
}

// Energy counter (Reg_s32l, ÷10 kWh) from the sum of two tariff sensors, clamped to int32.
// Leaves `shadow` untouched when either tariff is NaN, so transient gaps don't corrupt
// the Cerbo's energy deltas.
static void update_energy_shadow(uint16_t *shadow, float t1, float t2, const char *direction) {
  if (std::isnan(t1) || std::isnan(t2))
    return;
  double kwh = static_cast<double>(t1) + static_cast<double>(t2);
  double raw = kwh * 10.0;
  if (raw > static_cast<double>(INT32_MAX)) {
    ESP_LOGW(TAG, "Energy %s value %.1f kWh exceeds INT32_MAX, clamping", direction, kwh);
    raw = static_cast<double>(INT32_MAX);
  }
  auto val = static_cast<uint32_t>(std::max(0.0, raw));
  shadow[0] = static_cast<uint16_t>(val & 0xFFFF);
  shadow[1] = static_cast<uint16_t>(val >> 16);
}

void GridMeterComponent::refresh_sensors_() {
  // Total power (Reg_s32l, ÷10 W) at 0x0028-0x0029 = sum of configured phases
  int32_t total_pwr = 0;
  for (uint8_t ph = 0; ph < NUM_PHASES; ph++)
    total_pwr += this->refresh_phase_(ph);
  write_int32(this->registers_, 0x28, total_pwr);

  // Energy import total at 0x0034-0x0035, mirrored to L1 at 0x0040-0x0041.
  // DSMR provides only meter totals, so all energy is attributed to L1 (L2/L3 stay 0 in 3P mode)
  update_energy_shadow(this->energy_import_shadow_, this->energy_import_t1_->get_state(),
                       this->energy_import_t2_->get_state(), "import");
  this->registers_[0x0034] = this->energy_import_shadow_[0];
  this->registers_[0x0035] = this->energy_import_shadow_[1];
  this->registers_[0x0040] = this->energy_import_shadow_[0];
  this->registers_[0x0041] = this->energy_import_shadow_[1];

  // Energy export total at 0x004E-0x004F, mirrored to L1 at 0x0046-0x0047
  update_energy_shadow(this->energy_export_shadow_, this->energy_export_t1_->get_state(),
                       this->energy_export_t2_->get_state(), "export");
  this->registers_[0x004E] = this->energy_export_shadow_[0];
  this->registers_[0x004F] = this->energy_export_shadow_[1];
  this->registers_[0x0046] = this->energy_export_shadow_[0];
  this->registers_[0x0047] = this->energy_export_shadow_[1];

  // Frequency (Reg_u16, ÷10 Hz) at 0x0033 -- hold last good on NaN
  if (this->frequency_ != nullptr) {
    const float frequency = this->frequency_->get_state();
    if (!std::isnan(frequency))
      this->registers_[0x0033] = static_cast<uint16_t>(std::lround(clamp(frequency, 0.0f, 100.0f) * 10.0f));
  }
}

// ---------- TCP server ----------

// Drains all pending connections (ready() contract). With `reject`, every pending
// connection is closed immediately (used while the watchdog suspends service).
void GridMeterComponent::accept_clients_(bool reject, uint32_t now) {
  while (true) {
    struct sockaddr_storage addr{};
    socklen_t addr_len = sizeof(addr);
    auto sock = this->server_->accept_loop_monitored(reinterpret_cast<struct sockaddr *>(&addr), &addr_len);
    if (sock == nullptr)
      return;
    if (reject)
      continue;  // dropping the socket closes the connection
#ifdef USE_SOCKET_IPV4_ALLOW
    if (!this->allow_.admit(reinterpret_cast<const struct sockaddr *>(&addr), addr_len, TAG, now))
      continue;
#endif

    char peer[socket::SOCKADDR_STR_LEN];
    sock->getpeername_to(peer);

    Client *slot = nullptr;
    for (auto &c : this->clients_) {
      if (c.sock == nullptr) {
        slot = &c;
        break;
      }
    }
    if (slot == nullptr) {
      ESP_LOGW(TAG, "Max clients (%u) reached, rejecting %s", MAX_CLIENTS, peer);
      continue;
    }
    if (sock->setblocking(false) != 0) {
      ESP_LOGW(TAG, "Could not make client %s non-blocking: errno %d", peer, errno);
      continue;
    }
    int nodelay = 1;  // Modbus is small request/response frames; Nagle only adds latency
    if (sock->setsockopt(IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay)) != 0)
      ESP_LOGD(TAG, "Setting TCP_NODELAY for %s failed: errno %d", peer, errno);

    slot->sock = std::move(sock);
    slot->buf_len = 0;
    slot->last_recv_ms = now;
    ESP_LOGD(TAG, "Client %u connected from %s", this->client_index_(*slot), peer);
  }
}

void GridMeterComponent::close_client_(Client &c) {
  if (c.sock == nullptr)
    return;
  ESP_LOGD(TAG, "Closing client %u", this->client_index_(c));
  c.sock = nullptr;
  c.buf_len = 0;
}

void GridMeterComponent::process_client_(Client &c, uint32_t now) {
  if (now - c.last_recv_ms > CLIENT_TIMEOUT_MS) {
    ESP_LOGD(TAG, "Client %u timed out", this->client_index_(c));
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

void GridMeterComponent::process_frames_(Client &c) {
  while (c.buf_len >= 6) {
    uint16_t proto_id = encode_uint16(c.buf[2], c.buf[3]);
    uint16_t pdu_length = encode_uint16(c.buf[4], c.buf[5]);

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
      break;  // incomplete frame

    this->handle_frame_(c, frame_len);
    if (c.sock == nullptr)
      return;  // handle_frame_ closed the client (send failed)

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

void GridMeterComponent::handle_frame_(Client &c, uint16_t frame_len) {
  uint16_t txid = encode_uint16(c.buf[0], c.buf[1]);
  uint8_t uid = c.buf[6];
  uint8_t fc = c.buf[7];

  if (fc == 0x03 || fc == 0x04) {
    // FC03 / FC04: Read Holding/Input Registers
    if (frame_len < 12) {
      this->send_exception_(c, txid, uid, fc, 0x03);
      return;
    }
    uint16_t start = encode_uint16(c.buf[8], c.buf[9]);
    uint16_t count = encode_uint16(c.buf[10], c.buf[11]);
    ESP_LOGV(TAG, "FC%02X start=0x%04X count=%u", fc, start, count);

    if (count == 0 || count > 125) {
      this->send_exception_(c, txid, uid, fc, 0x03);  // Illegal Data Value
      return;
    }

    // Build response using sparse register lookup -- returns 0 for any unknown address
    uint8_t pdu[2 + 125 * 2];
    pdu[0] = fc;
    pdu[1] = static_cast<uint8_t>(count * 2);
    for (uint16_t i = 0; i < count; i++) {
      auto addr = static_cast<uint16_t>(static_cast<uint32_t>(start) + i);
      put_be16(&pdu[2 + i * 2], this->get_register_(addr));
    }
    this->send_response_(c, txid, uid, pdu, static_cast<uint8_t>(2 + count * 2));

  } else if (fc == 0x06) {
    // FC06: Write Single Register -- accept as no-op (echo request back)
    if (frame_len < 12) {
      this->send_exception_(c, txid, uid, fc, 0x03);
      return;
    }
    uint16_t addr = encode_uint16(c.buf[8], c.buf[9]);
    uint16_t val = encode_uint16(c.buf[10], c.buf[11]);
    ESP_LOGD(TAG, "FC06 write addr=0x%04X val=0x%04X (ignored)", addr, val);
    uint8_t pdu[5] = {fc, c.buf[8], c.buf[9], c.buf[10], c.buf[11]};
    this->send_response_(c, txid, uid, pdu, 5);

  } else if (fc == 0x10) {
    // FC16: Write Multiple Registers -- accept as no-op (echo address + count)
    if (frame_len < 13) {
      this->send_exception_(c, txid, uid, fc, 0x03);
      return;
    }
    uint16_t addr = encode_uint16(c.buf[8], c.buf[9]);
    uint16_t count = encode_uint16(c.buf[10], c.buf[11]);
    ESP_LOGD(TAG, "FC16 write addr=0x%04X count=%u (ignored)", addr, count);
    uint8_t pdu[5] = {fc, c.buf[8], c.buf[9], c.buf[10], c.buf[11]};
    this->send_response_(c, txid, uid, pdu, 5);

  } else {
    ESP_LOGW(TAG, "FC%02X unsupported", fc);
    this->send_exception_(c, txid, uid, fc, 0x01);  // Illegal Function
  }
}

void GridMeterComponent::send_response_(Client &c, uint16_t txid, uint8_t uid, const uint8_t *pdu, uint8_t pdu_len) {
  // MBAP header: transaction ID, protocol ID 0, length (unit ID + PDU), unit ID
  uint8_t frame[7 + 2 + 125 * 2];
  put_be16(&frame[0], txid);
  put_be16(&frame[2], 0x0000);
  put_be16(&frame[4], 1 + pdu_len);
  frame[6] = uid;
  memcpy(frame + 7, pdu, pdu_len);
  const ssize_t total = 7 + pdu_len;
  ssize_t sent = c.sock->write(frame, total);
  // Send buffer full (nothing written): drop this response and keep the connection;
  // the client re-polls within a second, so losing one reply is harmless
  if (sent == 0 || (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)))
    return;
  if (sent != total) {
    ESP_LOGW(TAG, "Client %u write failed (expected=%d, got=%d), closing", this->client_index_(c),
             static_cast<int>(total), static_cast<int>(sent));
    this->close_client_(c);
  }
}

void GridMeterComponent::send_exception_(Client &c, uint16_t txid, uint8_t uid, uint8_t fc, uint8_t code) {
  uint8_t pdu[2] = {static_cast<uint8_t>(fc | 0x80), code};
  this->send_response_(c, txid, uid, pdu, 2);
}

}  // namespace esphome::grid_meter

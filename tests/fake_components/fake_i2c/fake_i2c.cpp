#include "fake_i2c.h"

#include <cstring>
#include <vector>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace esphome::fake_i2c {

void FakeI2CBus::setup() {
  this->fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
  struct sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  strncpy(addr.sun_path, this->path_, sizeof(addr.sun_path) - 1);
  if (this->fd_ < 0 || ::connect(this->fd_, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0)
    this->mark_failed(LOG_STR("No test listening"));
}

bool FakeI2CBus::read_all_(uint8_t *data, size_t len) {
  while (len > 0) {
    const ssize_t n = ::read(this->fd_, data, len);
    if (n <= 0)
      return false;
    data += n;
    len -= n;
  }
  return true;
}

i2c::ErrorCode FakeI2CBus::write_readv(uint8_t address, const uint8_t *write_buffer, size_t write_count,
                                       uint8_t *read_buffer, size_t read_count) {
  if (this->is_failed())
    return i2c::ERROR_NOT_INITIALIZED;
  std::vector<uint8_t> request = {address, static_cast<uint8_t>(write_count >> 8), static_cast<uint8_t>(write_count),
                                  static_cast<uint8_t>(read_count >> 8), static_cast<uint8_t>(read_count)};
  request.insert(request.end(), write_buffer, write_buffer + write_count);
  if (::write(this->fd_, request.data(), request.size()) != static_cast<ssize_t>(request.size()))
    return i2c::ERROR_UNKNOWN;
  uint8_t status;
  if (!this->read_all_(&status, 1))
    return i2c::ERROR_UNKNOWN;
  if (status != i2c::ERROR_OK)
    return static_cast<i2c::ErrorCode>(status);
  return this->read_all_(read_buffer, read_count) ? i2c::ERROR_OK : i2c::ERROR_UNKNOWN;
}

}  // namespace esphome::fake_i2c

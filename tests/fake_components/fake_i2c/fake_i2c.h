#pragma once

#include "esphome/components/i2c/i2c_bus.h"
#include "esphome/core/component.h"

namespace esphome::fake_i2c {

/// Forwards each transaction to the test and waits for its answer.
/// Request: address, write length (16 bit BE), read length (16 bit BE), written bytes.
/// Answer: i2c::ErrorCode, then (when it is 0) the bytes read.
class FakeI2CBus : public i2c::I2CBus, public Component {
 public:
  explicit FakeI2CBus(const char *path) : path_(path) {}

  void setup() override;
  float get_setup_priority() const override { return setup_priority::BUS; }
  i2c::ErrorCode write_readv(uint8_t address, const uint8_t *write_buffer, size_t write_count, uint8_t *read_buffer,
                             size_t read_count) override;

 protected:
  bool read_all_(uint8_t *data, size_t len);

  const char *path_;
  int fd_{-1};
};

}  // namespace esphome::fake_i2c

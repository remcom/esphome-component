#pragma once

#include "esphome/components/voltage_sampler/voltage_sampler.h"

namespace esphome::fake_adc {

class FakeADC : public voltage_sampler::VoltageSampler {
 public:
  explicit FakeADC(float voltage) : voltage_(voltage) {}
  void set_voltage(float voltage) { this->voltage_ = voltage; }
  float sample() override { return this->voltage_; }

 protected:
  float voltage_;
};

}  // namespace esphome::fake_adc

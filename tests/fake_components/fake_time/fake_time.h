#pragma once

#include "esphome/components/time/real_time_clock.h"

namespace esphome::fake_time {

// Invalid (1970) until the first set_time().
class FakeTime : public time::RealTimeClock {
 public:
  void update() override {}
  time_t timestamp_now() override { return this->timestamp_; }
  void set_time(time_t timestamp) { this->timestamp_ = timestamp; }

 protected:
  time_t timestamp_{0};
};

}  // namespace esphome::fake_time

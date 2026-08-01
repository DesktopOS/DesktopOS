#pragma once

#include <stdint.h>

namespace desktop::kernel::machine::raspi4b {

class Mbox {
public:
  enum class Clock {
    kUart = 2,
  };

  static void getArmMemory(uint32_t &base, uint32_t &size);
  static void setClockRate(Clock clockId, uint32_t hz, uint32_t skip);
};

} // namespace desktop::kernel::machine::raspi4b
#pragma once

#include <stdint.h>

namespace desktop::kernel::machine::raspi4b {

class Gpio {
public:
  enum class Mode {
    kInput = 0b000,
    kOutput = 0b001,
    kAlt0 = 0b100,
    kAlt1 = 0b101,
    kAlt2 = 0b110,
    kAlt3 = 0b111,
    kAlt4 = 0b011,
    kAlt5 = 0b010,
  };

  enum class PuPd {
    kNone = 0b00,
    kPullUp = 0b01,
    kPullDown = 0b10,
  };

  static void selectFunction(uint32_t pin, Mode mode);
  static void setPullUpPullDown(uint32_t pin, PuPd mode);
};

} // namespace desktop::kernel::machine::raspi4b
#pragma once

#include <stdint.h>

namespace desktop::kernel::machine::raspi4b {

class Mmio {
public:
  static void init();
  static uint32_t read(uint32_t reg);
  static void write(uint32_t reg, uint32_t val);
};

} // namespace desktop::kernel::machine::raspi4b
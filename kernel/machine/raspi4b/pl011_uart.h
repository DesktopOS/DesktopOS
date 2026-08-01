#pragma once

#include <stddef.h>

namespace desktop::kernel::machine::raspi4b {

class Pl011Uart {
public:
  static void init();
  static void write(const char *data, size_t size);
};
} // namespace desktop::kernel::machine::raspi4b

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Registers of a simulated display engine
 *   Desktop Drivers
 **********************************************************/
#pragma once
#define DESKTOP_INTEL_MMIO_H
#include "display.h"

#include <base/clock.h>
#include <chrono>
#include <cstdint>

namespace desktop::intel_gpu {

// The driver's Mmio (drivers/intelgpu/mmio.h) onto a simulated display engine. A test's build
// includes this before anything else, in its place.
class Mmio {
public:
  uint32_t read(uint32_t offset) const { return device_->read(offset); }
  void write(uint32_t offset, uint32_t value) const { device_->write(offset, value); }
  uint32_t modify(uint32_t offset, uint32_t clear, uint32_t set) const {
    auto value = (read(offset) & ~clear) | set;
    write(offset, value);
    return value;
  }
  bool spin(uint32_t offset, uint32_t mask, uint32_t value, std::chrono::microseconds limit,
            uint32_t *last = nullptr) const {
    auto deadline = base::MonotonicClock::now() + limit;
    while (true) {
      auto read = this->read(offset);
      if (last) {
        *last = read;
      }
      if ((read & mask) == value) {
        return true;
      }
      if (base::MonotonicClock::now() >= deadline) {
        return false;
      }
    }
  }

  simulation::Display *device_ = nullptr;
};
} // namespace desktop::intel_gpu

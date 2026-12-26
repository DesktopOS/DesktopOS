/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel GPU registers
 *   Desktop Drivers
 **********************************************************/
// Named rather than once, since the display engine's host test gives its own in its place
// (simulation/mmio.h).
#ifndef DESKTOP_INTEL_MMIO_H
#define DESKTOP_INTEL_MMIO_H
#include <chrono>
#include <cstdint>

namespace desktop::intel_gpu {

// The registers in BAR 0.
class Mmio {
public:
  uint32_t read(uint32_t offset) const {
    return *reinterpret_cast<volatile uint32_t *>(base_ + offset);
  }
  void write(uint32_t offset, uint32_t value) const {
    *reinterpret_cast<volatile uint32_t *>(base_ + offset) = value;
  }
  uint64_t read64(uint32_t offset) const {
    return uint64_t{read(offset)} | (uint64_t{read(offset + 4)} << 32);
  }
  void write64(uint32_t offset, uint64_t value) const {
    write(offset, static_cast<uint32_t>(value));
    write(offset + 4, static_cast<uint32_t>(value >> 32));
  }
  // Clears `clear` and sets `set`, returning what was written.
  uint32_t modify(uint32_t offset, uint32_t clear, uint32_t set) const {
    auto value = (read(offset) & ~clear) | set;
    write(offset, value);
    return value;
  }

  // Spins until the register's `mask` bits read `value`, for at most `limit`. For the waits of
  // microseconds Linux makes with intel_de_wait; longer ones sleep (Engine::poll). True if reached.
  bool spin(uint32_t offset, uint32_t mask, uint32_t value, std::chrono::microseconds limit,
            uint32_t *last = nullptr) const {
    auto deadline = std::chrono::steady_clock::now() + limit;
    while (true) {
      auto read = this->read(offset);
      if (last) {
        *last = read;
      }
      if ((read & mask) == value) {
        return true;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
    }
  }

  volatile uint8_t *base_ = nullptr;
};
} // namespace desktop::intel_gpu
#endif

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Registers as what drives them uses them
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

namespace desktop::drivers {
// A device's registers, each of 32 bits, by their offsets. A test on the build machine has its own.
class RegisterBlock {
public:
  virtual ~RegisterBlock() = default;
  virtual uint32_t read(size_t at) = 0;
  virtual void write(size_t at, uint32_t value) = 0;

  // Changes the bits of `mask` to those of `value`.
  void change(size_t at, uint32_t mask, uint32_t value) {
    write(at, (read(at) & ~mask) | (value & mask));
  }
};

// Those of a device that is there, which stay mapped for as long as this is used.
class MappedBlock final : public RegisterBlock {
public:
  explicit MappedBlock(volatile uint8_t *base) : base_(base) {}

  uint32_t read(size_t at) override { return place(at); }
  void write(size_t at, uint32_t value) override { place(at) = value; }

private:
  volatile uint32_t &place(size_t at) const {
    return *reinterpret_cast<volatile uint32_t *>(base_ + at);
  }

  volatile uint8_t *base_;
};
} // namespace desktop::drivers

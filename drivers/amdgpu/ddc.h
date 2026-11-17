/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU DDC lines through the I2C engine
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <cstdint>
#include <span>

namespace desktop::amdgpu {

// One DDC line, read and written through the display engine's I2C engine as amdgpu's dce_i2c_hw.c
// reads it on DCN 1.0: the pins handed to the engine in I2C rather than AUX mode, the engine taken
// from the display microcontroller, a write of the offset and a read after a repeated start queued
// as two transactions, the status polled, and the bytes read back from the engine's buffer. What an
// HDMI sink's EDID and a dual-mode adaptor's identification are read with; see The HDMI port in the
// README.
class DdcLine {
public:
  DdcLine(const Mmio &mmio, unsigned line) : mmio_(mmio), line_(line) {}

  // The most read at once: the engine's buffer holds the bytes of both transactions, and an EDID
  // block is what is read.
  static constexpr size_t kMaxRead = 128;

  enum class Result { kOk, kBusy, kNack, kFailed, kTimeout };

  // Writes `offset` to the device at 7-bit `address`, then reads `into.size()` bytes from it, at
  // most kMaxRead. Polls with short sleeps, so it holds the calling thread for as long as the
  // transfer takes at 100 kHz: about 13 ms for 128 bytes.
  Result read(uint8_t address, uint8_t offset, std::span<uint8_t> into);

  // The most written at once.
  static constexpr size_t kMaxWrite = 16;

  // Writes `offset`, then `bytes`, to the device at 7-bit `address`, in one transaction, as an
  // HDMI sink's SCDC registers are written. At most kMaxWrite bytes.
  Result write(uint8_t address, uint8_t offset, std::span<const uint8_t> bytes);

  static const char *describe(Result result);

private:
  bool acquire();
  void release();
  bool begin();
  Result run(unsigned transactions);
  void end();
  uint32_t select() const;

  const Mmio &mmio_;
  unsigned line_;
};
} // namespace desktop::amdgpu

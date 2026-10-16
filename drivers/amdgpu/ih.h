/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU interrupt handler
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"
#include "registers.h"

#include <cstdint>

namespace desktop::amdgpu {

// The IH's ring 0, as vega10_ih.c drives it but without a doorbell: engines report interrupts as
// 32-byte entries the IH writes into a ring in the carve-out, then it signals the function's first
// MSI-X vector. The driver reads entries up to the write pointer the IH writes back, and returns
// them by moving the read pointer register, which re-arms the vector.
class InterruptRing {
public:
  // `ring` is a power-of-two number of bytes, at most 256 KB. `writeback` is where the IH writes
  // its write pointer.
  InterruptRing(const Mmio &mmio, CarveOutRange ring, CarveOutRange writeback)
      : mmio_(mmio), ring_(ring), writeback_(writeback) {}

  // Sets the bus interface's interrupt controls as nbio_v7_0_ih_control does, with `dummyPage` for
  // the IH's dummy reads, then enables the ring. Unlike amdgpu's, the ring is addressed in the
  // GPU's own address space (MC_SPACE 4), reaching the carve-out through the MMHUB's system
  // aperture.
  void start(const CarveOutRange &dummyPage);

  // One entry, as amdgpu_ih_decode_iv_helper reads it.
  struct Entry {
    uint8_t client = 0;
    uint8_t source = 0;
    uint8_t ring = 0;
    uint8_t vmid = 0;
    uint64_t timestamp = 0;
    uint16_t pasid = 0;
    uint32_t data[4] = {};
  };

  // vega10_ih_toggle_interrupts(false), before a suspend: the ring stops taking entries and
  // raising interrupts. start takes it up again, empty.
  void stop();

  // Takes the next entry. False when there are none; the caller then calls release.
  bool take(Entry &entry);

  // Tells the IH every entry taken has been handled.
  void release();

  // Whether the write pointer reported the ring overflowing since the last release; the entries
  // taken since then may have skipped some.
  bool overflowed() const { return overflowed_; }

  uint32_t readPointer() const { return rptr_; }
  uint32_t writtenBackWritePointer() const { return read32(writeback_.cpu); }

private:
  const Mmio &mmio_;
  CarveOutRange ring_;
  CarveOutRange writeback_;
  // In bytes, wrapped to the ring.
  uint32_t rptr_ = 0;
  bool overflowed_ = false;
};
} // namespace desktop::amdgpu

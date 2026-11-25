/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU system DMA engine
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"
#include "registers.h"

#include <cstdint>

namespace desktop::amdgpu {

// SDMA 4.1's graphics queue, as sdma_v4_0.c drives it but without a doorbell: the driver writes
// packets into a ring in the carve-out, moves the write pointer register, and polls memory for what
// the engine writes back, or takes the trap it raises through the IH. Every address given to the
// engine is a GPU address in the frame buffer, which reaches memory through the MMHUB's system
// aperture. Only bring-up's checks use it; see the README's Current behavior.
class Sdma {
public:
  // `ring` is the ring buffer, a power-of-two number of dwords. `writeback` is a page the engine
  // writes its read pointer and this class's fences to.
  Sdma(const Mmio &mmio, CarveOutRange ring, CarveOutRange writeback)
      : mmio_(mmio), ring_(ring), writeback_(writeback) {}

  // Writes amdgpu's golden settings, unhalts the engine and starts the ring, as sdma_v4_0_start
  // does after the PSP has loaded its firmware and the SMU has powered it up. Raven2 is told a
  // different address configuration.
  void start(bool raven2);

  // sdma_v4_0_ring_test_ring: one WRITE_LINEAR packet storing a value to the writeback page. True
  // if the value lands in time.
  bool testRing();

  // Fills `target`, whose size is a multiple of four and at most 4 MB, with `pattern` (a
  // CONST_FILL packet), then writes a fence. True if the fence lands in time; the caller checks
  // the memory.
  bool fill(const CarveOutRange &target, uint32_t pattern);

  // Lets the engine raise interrupts through the IH (SDMA0_CNTL's TRAP_ENABLE).
  void enableTrap();

  // sdma_v4_0_hw_fini up to its PowerDownSdma: once the engine reports itself idle, context
  // switching off, the ring and its indirect buffers off, and the engine halted. False, with
  // nothing changed, if it is not idle within amdgpu's usual 100 ms.
  bool stop();

  // Writes a fence and then a TRAP packet, as sdma_v4_0_ring_emit_fence does, so the IH receives an
  // SDMA trap once the fence is in memory. Returns the fence's value.
  uint32_t signal();

  // Whether the fence written by `signal` holds `value`.
  bool signalled(uint32_t value) const;

  // Where the engine's read pointer is, from its register and its writeback, in bytes.
  uint64_t readPointer() const;
  uint64_t writtenBackReadPointer() const;
  uint64_t writePointer() const { return wptr_ * 4; }

private:
  void emit(uint32_t dword);
  // Pads the ring with NOPs to amdgpu's 256-dword alignment and moves the write pointer.
  void commit();
  // Polls a writeback dword for `value` for amdgpu's usual 100 ms.
  bool await(size_t offset, uint32_t value) const;

  const Mmio &mmio_;
  CarveOutRange ring_;
  CarveOutRange writeback_;
  // In dwords, from the ring's start; it only grows, and wraps when used as an index.
  uint64_t wptr_ = 0;
  uint32_t fenceValue_ = 0;
};
} // namespace desktop::amdgpu

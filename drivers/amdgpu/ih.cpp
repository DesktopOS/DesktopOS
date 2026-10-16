/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU interrupt handler
 *   Desktop Drivers
 **********************************************************/
#include "ih.h"

#include <bit>
#include <cstring>

namespace desktop::amdgpu {
namespace {

// IH_RB_CNTL's MC_SPACE for an address in the GPU's own address space, as amdgpu uses for rings in
// the frame buffer; amdgpu's ring 0 is in system memory, which is 1.
constexpr uint32_t kMcSpaceGpu = 4;

constexpr size_t kEntrySize = 32;
constexpr unsigned kDummyPageShift = 8;
} // namespace

void InterruptRing::start(const CarveOutRange &dummyPage) {
  memset(const_cast<uint8_t *>(ring_.cpu), 0, ring_.size);
  memset(const_cast<uint8_t *>(writeback_.cpu), 0, writeback_.size);
  publish();

  // vega10_ih_toggle_interrupts(false).
  mmio_.write(kIhRbCntl, mmio_.read(kIhRbCntl) & ~(kIhRbEnable | kIhEnableInterrupt));
  mmio_.write(kIhRbRptr, 0);
  mmio_.write(kIhRbWptr, 0);

  // nbio_v7_0_ih_control: dummy reads as MSI wants them, and snooped writes.
  mmio_.write(kInterruptCntl2, static_cast<uint32_t>(dummyPage.physical >> kDummyPageShift));
  mmio_.write(kInterruptCntl, mmio_.read(kInterruptCntl) &
                                  ~(kInterruptDummyReadOverride | kInterruptRequestNonSnoop));

  // vega10_ih_enable_ring.
  mmio_.write(kIhRbBase, static_cast<uint32_t>(ring_.gpu >> 8));
  mmio_.write(kIhRbBaseHi, static_cast<uint32_t>(ring_.gpu >> 40) & 0xff);

  auto control = mmio_.read(kIhRbCntl);
  control &= ~(kIhMcSpaceMask | kIhRbSizeMask | kIhMcReadOnly | kIhMcVmidMask);
  control |= (kMcSpaceGpu << kIhMcSpaceShift) | kIhWptrOverflowClear | kIhWptrOverflowEnable |
             (static_cast<uint32_t>(std::countr_zero(ring_.size / 4)) << kIhRbSizeShift) |
             kIhWptrWriteback | kIhMcSnoop | kIhRptrRearm;
  mmio_.write(kIhRbCntl, control);

  mmio_.write(kIhRbWptrAddrLo, static_cast<uint32_t>(writeback_.gpu));
  mmio_.write(kIhRbWptrAddrHi, static_cast<uint32_t>(writeback_.gpu >> 32) & 0xffff);
  mmio_.write(kIhRbWptr, 0);
  mmio_.write(kIhRbRptr, 0);
  mmio_.write(kIhDoorbellRptr, 0);
  rptr_ = 0;

  // vega10_ih_toggle_ring_interrupts(true).
  control = mmio_.read(kIhRbCntl);
  mmio_.write(kIhRbCntl, control | kIhRbEnable | kIhRbGpuTimestamp | kIhEnableInterrupt);
}

void InterruptRing::stop() {
  mmio_.write(kIhRbCntl, mmio_.read(kIhRbCntl) & ~(kIhRbEnable | kIhEnableInterrupt));
}

bool InterruptRing::take(Entry &entry) {
  // vega10_ih_get_wptr: the written-back pointer, and on overflow the register's, continuing from
  // the oldest entry not yet overwritten and clearing the overflow so the next is seen.
  auto wptr = read32(writeback_.cpu);
  if (wptr & kIhWptrOverflow) {
    wptr = mmio_.read(kIhRbWptr);
    if (wptr & kIhWptrOverflow) {
      overflowed_ = true;
      rptr_ = static_cast<uint32_t>(((wptr & kIhWptrOffsetMask) + kEntrySize) % ring_.size);
      auto control = mmio_.read(kIhRbCntl);
      mmio_.write(kIhRbCntl, control | kIhWptrOverflowClear);
      mmio_.write(kIhRbCntl, control & ~kIhWptrOverflowClear);
    }
  }

  wptr &= kIhWptrOffsetMask;
  if (rptr_ == wptr) {
    return false;
  }

  uint32_t dw[8];
  for (size_t i = 0; i < 8; ++i) {
    dw[i] = read32(ring_.cpu + rptr_ + i * 4);
  }

  entry.client = static_cast<uint8_t>(dw[0]);
  entry.source = static_cast<uint8_t>(dw[0] >> 8);
  entry.ring = static_cast<uint8_t>(dw[0] >> 16);
  entry.vmid = static_cast<uint8_t>((dw[0] >> 24) & 0xf);
  entry.timestamp = dw[1] | (uint64_t{dw[2] & 0xffff} << 32);
  entry.pasid = static_cast<uint16_t>(dw[3]);
  memcpy(entry.data, dw + 4, sizeof(entry.data));

  rptr_ = static_cast<uint32_t>((rptr_ + kEntrySize) % ring_.size);
  return true;
}

void InterruptRing::release() {
  // vega10_ih_set_rptr without a doorbell. With RPTR_REARM, this also re-arms the MSI.
  mmio_.write(kIhRbRptr, rptr_);
  overflowed_ = false;
}
} // namespace desktop::amdgpu

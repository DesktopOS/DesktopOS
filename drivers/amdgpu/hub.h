/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU memory hub
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"
#include "registers.h"

#include <cstdint>

namespace desktop::amdgpu {

// The MMHUB's VMID 0, the address space SDMA's kernel queue runs in, set up as mmhub_v1_0.c's
// gart_enable does: the system aperture covers the frame buffer, so a GPU address in the carve-out
// reaches it untranslated; the L1 TLB and L2 cache are on; and context 0 translates a GART range
// below the frame buffer through a one-level page table. The GFXHUB, which the graphics engines
// use, has the same registers at other offsets and is not programmed yet.
class MemoryHub {
public:
  explicit MemoryHub(const Mmio &mmio) : mmio_(mmio) {}

  // `frameBufferStart` and `frameBufferEnd` are the frame buffer's first and last GPU addresses.
  // `pageTable` is one zeroed page, so every GART address is invalid and faults to `defaultPage`,
  // as does an access in the aperture that maps nothing.
  void enableSystemDomain(uint64_t frameBufferStart, uint64_t frameBufferEnd,
                          const CarveOutRange &pageTable, const CarveOutRange &defaultPage);

  // Invalidates VMID 0's translations and waits for the hub to acknowledge. False if it does not.
  bool flush();

  struct Fault {
    uint32_t status = 0;
    // The page the fault was on, as a GPU address.
    uint64_t address = 0;
  };

  // The last protection fault the L2 recorded, for a report after an engine stalls.
  Fault lastFault() const;

private:
  void modify(const Register &reg, uint32_t clear, uint32_t set);

  const Mmio &mmio_;
};
} // namespace desktop::amdgpu

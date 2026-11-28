/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel debug support initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include "debug_int.h"

namespace desktop::kernel::boot {

// Remaps the firmware scanout, which the console has used through a boot page table since kernel
// entry, before switching to the kernel's own address space and discarding the boot tables.
//
// Write-combining rather than uncached: each glyph is a run of consecutive stores, and uncached
// makes each a separate bus transaction. Small pages can express WC, unlike the boot mapping. PAT
// must be programmed before the entry selects its WC slot.
void machineMapEarlyDevices() {
  physaddr_t framebuffer = 0;
  uint64_t extent = 0;
  FramebufferLayout layout{};
  if (!bootFramebuffer(framebuffer, extent, layout)) {
    return;
  }

  initializeBootPat();

  auto *address = reinterpret_cast<void *>(Layout.earlyDevices);
  mapPageRange(address, framebuffer, extent, MemoryPermissions::kReadWrite,
               MemoryCache::kWriteCombining);
  consoleInitialize(address, layout);
}

// Nothing to prepare: QEMU's debug console has no divisor, FIFO or modem control. The hook exists
// for boards with a real UART, such as the virt board.
void initializeDebugging() {}
} // namespace desktop::kernel::boot

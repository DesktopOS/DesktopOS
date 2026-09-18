/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel debug support initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include "debug_int.h"

namespace desktop::kernel::boot {

// The firmware's scanout, which the console has been drawing into through a boot page table since
// kernel entry. Remapped here, before the switch to the kernel's own address space, because the
// boot tables go with it.
//
// Write combining rather than uncached: every glyph is a run of stores to consecutive addresses,
// and uncached makes each of them a separate bus transaction. Small pages, so unlike the boot
// mapping this can express it. Program PAT before the page table entry selects its WC slot.
void machineMapEarlyDevices() {
  physaddr_t framebuffer = 0;
  uint64_t extent = 0;
  FramebufferLayout layout{};
  if (!bootFramebuffer(framebuffer, extent, layout)) {
    return;
  }

  initializeBootPat();

  auto *address = reinterpret_cast<void *>(kEarlyDeviceBase);
  mapPageRange(address, framebuffer, extent, MemoryPermissions::kReadWrite,
               MemoryCache::kWriteCombining);
  consoleInitialize(address, layout);
}

// The debug port needs no preparation at all: QEMU's debug console has no divisor, no FIFO and no
// modem control register, which is most of why it is what this machine uses. The hook stays because
// a board with a real UART on it -- the virt board -- still has one to program.
void initializeDebugging() {}
} // namespace desktop::kernel::boot

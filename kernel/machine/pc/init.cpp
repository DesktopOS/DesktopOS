/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel debug support initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "debug_int.h"
#include <arch/pte.h>
#include <kernel/boot.h>
#include <kernel/memory.h>

namespace desktop::kernel::boot {

// The VGA text framebuffer, which console.cpp writes through. Mapped here rather than in
// kernel/memory/init.cpp because the address is a fact about this board, and mapped before the
// switch to the kernel's own address space because the console is what a panic after that switch
// would report itself on.
void machineMapEarlyDevices() {
  reservePte(reinterpret_cast<void *>(0xffffffff800b8000));
  mapPage(reinterpret_cast<void *>(0xffffffff800b8000), 0xb8000, MemoryPermissions::kReadWrite);
}

// The debug port needs no preparation at all: QEMU's debug console has no divisor, no FIFO and no
// modem control register, which is most of why it is what this machine uses. The hook stays because
// a board with a real UART on it -- the virt board -- still has one to program.
void initializeDebugging() {}
} // namespace desktop::kernel::boot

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

#ifdef DBG

void initializeDebugging() {
  writePort8(0x3f8 + 1, 0x00); // Disable all interrupts.
  writePort8(0x3f8 + 3, 0x80); // Enable DLAB (set baud rate divisor).
  writePort8(0x3f8 + 0, 0x01); // Set divisor to 3 (lo byte) 38400 baud.
  writePort8(0x3f8 + 1, 0x00); //                  (hi byte)
  writePort8(0x3f8 + 3, 0x03); // 8 bits, no parity, one stop bit.
  writePort8(0x3f8 + 2, 0xC7); // Enable FIFO, clear them, with 14-byte threshold.
  writePort8(0x3f8 + 4, 0x0B); // IRQs enabled, RTS/DSR set.
}

#else // DBG

void InitializeDebugging() {}

#endif
} // namespace desktop::kernel::boot

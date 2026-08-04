/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel debug support initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/debug.h>

namespace desktop::kernel::boot {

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

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel debug port
 *   Desktop Kernel Core Component
 **********************************************************/
#include "debug_int.h"

namespace desktop::kernel {

// QEMU's debug console, at port 0xe9 on q35. One write per character with nothing to wait for or
// program: no status register, FIFO or baud rate. That is why it is used instead of the 16550 at
// 0x3f8, which needs a line status read and a spin per byte.
//
// Only exists under QEMU. A real PC ignores writes to 0xe9, the same as a machine with nothing on
// COM1.
void machineDebugPut(char c) { writePort8(0xe9, c); }
} // namespace desktop::kernel

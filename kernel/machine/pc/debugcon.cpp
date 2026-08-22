/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel debug port
 *   Desktop Kernel Core Component
 **********************************************************/
#include "debug_int.h"

namespace desktop::kernel {

// QEMU's debug console, which q35 carries at port 0xe9. One write per character with nothing to
// wait for and nothing to program: it has no status register, no FIFO and no baud rate, because
// there is no wire on the other end. That is the whole of why it is here rather than the 16550 at
// 0x3f8, whose every byte cost a line status read and a spin to reach the same terminal.
//
// It exists only under QEMU. A real PC decodes nothing at 0xe9 and the write is discarded, which is
// the same silence a machine with nothing plugged into COM1 gives.
void machineDebugPut(char c) { writePort8(0xe9, c); }
} // namespace desktop::kernel

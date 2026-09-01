/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel debug support initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include "debug_int.h"
#include <kernel/boot.h>

namespace desktop::kernel::boot {

// Nothing. This board mapped the VGA text framebuffer here for kernel::console to write through,
// and there is no kernel console -- see services/output.md. The hook stays because it is where a
// board that does have something to map before the switch to the kernel's own address space would
// map it.
void machineMapEarlyDevices() {}

// The debug port needs no preparation at all: QEMU's debug console has no divisor, no FIFO and no
// modem control register, which is most of why it is what this machine uses. The hook stays because
// a board with a real UART on it -- the virt board -- still has one to program.
void initializeDebugging() {}
} // namespace desktop::kernel::boot

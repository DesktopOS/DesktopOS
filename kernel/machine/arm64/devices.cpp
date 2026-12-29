/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Early device mapping
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/boot.h>

namespace desktop::kernel::boot {
// Nothing to map. The devices the kernel itself drives, the PL011 and the interrupt controller, are
// in the Device gigabyte kernel/arch/aarch64 maps at Layout.earlyDevices, which every address space
// it builds keeps (earlyDeviceAddress).
void machineMapEarlyDevices() {}
} // namespace desktop::kernel::boot

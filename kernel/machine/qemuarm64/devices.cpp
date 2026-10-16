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
// Nothing to map. The only device this machine has a driver for is the PL011, and the Device block
// descriptor that kernel/arch/aarch64 installs over the gigabyte below kernel_mapping_addr already
// reaches it -- which is the whole reason that block exists.
void machineMapEarlyDevices() {}
} // namespace desktop::kernel::boot

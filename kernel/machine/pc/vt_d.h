/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel I/O virtualization
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// The VT-d units DMAR describes, which the kernel reports and drives; see kernel/iommu.md.
namespace desktop::kernel::vtd {
// Prints each unit DMAR describes: where its registers are, what it can do, the state firmware left
// it in and the devices behind it, with the memory DMAR reserves for some of them. Then turns each
// on with every requester blocked, and makes it translate the requesters devices are created for,
// unless the boot command line has iommu=0, or iommugpu=0 for the graphics device's own unit, or
// the unit cannot be driven, which the report says. Runs once at boot, before the first user
// process, and needs the memory manager, message interrupts and MCFG.
void start();
} // namespace desktop::kernel::vtd

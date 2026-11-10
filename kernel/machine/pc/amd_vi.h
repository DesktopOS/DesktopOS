/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD I/O virtualization
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// The AMD-Vi units IVRS describes, which the kernel reports and drives; see
// kernel/iommu-proposal.md.
namespace desktop::kernel::amdvi {
// Prints each unit IVRS describes, from the highest IVHD type firmware gives for it: where its
// registers are, the state firmware left it in, the requesters it sees and how, and IVRS's memory
// ranges. Then turns each on with every requester blocked, and makes it translate the requesters
// devices are created for, unless the boot command line has iommu=0 or the unit cannot be driven,
// which the report says. Runs once at boot, before the first user process, and needs the memory
// manager, message interrupts and MCFG.
void start();
} // namespace desktop::kernel::amdvi

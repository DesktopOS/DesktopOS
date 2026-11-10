/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD I/O virtualization
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// The AMD-Vi units IVRS describes. The kernel finds them and reports them, and nothing translates
// yet; see kernel/iommu-proposal.md.
namespace desktop::kernel::amdvi {
// Prints each unit IVRS describes, from the highest IVHD type firmware gives for it: where its
// registers are, the state firmware left it in, the requesters it sees and how, and IVRS's memory
// ranges. Runs once at boot, before the first user process, and reads the tables, so it must come
// after the memory manager can map I/O space.
void discover();
} // namespace desktop::kernel::amdvi

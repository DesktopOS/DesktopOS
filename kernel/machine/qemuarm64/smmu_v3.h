/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Arm SMMUv3
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include "boot_int.h"

// The SMMUv3 units the devicetree describes. The kernel finds them and reports them, and nothing
// translates yet; see kernel/iommu-proposal.md.
namespace desktop::kernel::smmuv3 {
// Prints each unit: where its registers are, what its ID registers say it can do, the state the
// firmware left it in, its interrupts, and the streams PCI requesters present to it. Runs once at
// boot, before the first user process.
void discover(const boot::IommuDescription &description);
} // namespace desktop::kernel::smmuv3

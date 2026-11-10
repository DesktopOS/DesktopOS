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

// The SMMUv3 units the devicetree describes, translating the requesters in front of them. See
// kernel/iommu-proposal.md.
namespace desktop::kernel::smmuv3 {
// Reports each unit (where its registers are, what its ID registers say, the state firmware left
// it in, its interrupts, and the streams PCI requesters present to it), then turns on each one the
// kernel can drive, with every requester blocked until a Device names it. A unit that cannot be
// driven is left as firmware left it, with a line saying why. Runs once at boot, after message
// interrupts are set up and before the first user process.
void start(const boot::IommuDescription &description);
} // namespace desktop::kernel::smmuv3

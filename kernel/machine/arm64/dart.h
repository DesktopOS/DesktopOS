/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple's IOMMU
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include "boot_int.h"

// The DARTs in front of a Mac's PCIe ports and USB controllers, translating what is behind them.
// See kernel/iommu.md.
namespace desktop::kernel::dart {
// Takes each DART the PCI host's devices are behind, and those of the USB controllers, so that they
// reach no memory but what a Device that names them is given. A DART is without power until the
// driver of the host or controller has turned it on, so none of its registers is touched before
// then. Runs once at boot, before the first user process.
void start(const boot::IommuDescription &description);
} // namespace desktop::kernel::dart

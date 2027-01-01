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

// The DARTs in front of a Mac's PCIe ports, translating what is behind them. See kernel/iommu.md.
namespace desktop::kernel::dart {
// Takes each DART the PCI host's devices are behind, so that they reach no memory until a Device
// names them. A DART is without power until the host's driver has turned the host on, so none of
// its registers is touched before then. Runs once at boot, before the first user process.
void start(const boot::IommuDescription &description);
} // namespace desktop::kernel::dart

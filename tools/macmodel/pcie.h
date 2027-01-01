/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: PCIe
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// The PCIe host, the two of its ports the laptop uses, the IOMMU of each, and behind the first, in
// the wireless card's place, a device that writes to memory when it is asked to. The second port is
// the card reader's, which has no power.
namespace desktop::macmodel {
// The memory the devices and the IOMMUs may reach.
void setPcieMemory(uint64_t base, uint64_t size);

// Whether an address is the host's, an IOMMU's or a device's, and whether it is in the windows its
// devices are in, which are not mapped as the chip's registers are.
bool isPcie(uint64_t address);
bool isPcieWindow(uint64_t address);

// Whether an address is in configuration space, where an access may be of one, two or four bytes.
bool isPcieConfiguration(uint64_t address);

uint32_t readPcie(uint64_t address, unsigned size);
void writePcie(uint64_t address, unsigned size, uint32_t value);
} // namespace desktop::macmodel

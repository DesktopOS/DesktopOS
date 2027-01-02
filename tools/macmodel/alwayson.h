/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the always-on processor
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// The processor that is on while the others sleep, as far as the built-in microphones need it: its
// memory, its mailbox, its service for sound, its IOMMU and the DMA controller beside it. Called
// with the sound hardware's lock held.
namespace desktop::macmodel {
bool isAlwaysOn(uint64_t address);
uint64_t readAlwaysOn(uint64_t address, bool wide);
void writeAlwaysOn(uint64_t address, uint64_t value, bool wide);

// As advanceSound is.
uint64_t advanceMicrophones(uint64_t now);
} // namespace desktop::macmodel

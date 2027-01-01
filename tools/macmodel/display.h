/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the built-in display
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// The coprocessor that runs the built-in display and the two IOMMUs in front of it, which are
// locked and translate as the kernel starts, with the boot loader's picture on the screen.
namespace desktop::macmodel {
// `screen` is the boot loader's picture, with room after it for the tables the IOMMUs start with.
void initializeDisplay(uint64_t screen);

// Whether an address is the coprocessor's mailbox's or an IOMMU's. A mailbox's message is 64 bits,
// and every other register 32.
bool isDisplay(uint64_t address);
uint64_t readDisplay(uint64_t address, bool wide);
void writeDisplay(uint64_t address, uint64_t value, bool wide);

// Draws what is on the screen where the boot loader's picture was, in the same format, unless that
// is what is on it, and counts that it has.
void drawDisplay();
} // namespace desktop::macmodel

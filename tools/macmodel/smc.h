/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the SMC
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// The laptop's system management controller, of which there is what turns the machine off.
namespace desktop::macmodel {
void initializeSmc();

// Whether a register is its mailbox's or in its memory. A mailbox's messages are read and written
// 64 bits at a time, and everything else 32.
bool isSmc(uint64_t address);
uint64_t readSmc(uint64_t address, bool wide);
void writeSmc(uint64_t address, uint64_t value, bool wide);

// Turns the machine off, or restarts it, once the time has come after it was told to. To be called
// whenever some processor arrives in the monitor.
void checkSmc();
} // namespace desktop::macmodel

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

// The laptop's system management controller: what turns the machine off, its battery, lid and
// clock, and some of what it measures.
namespace desktop::macmodel {
// `seconds` is the time, since the epoch.
void initializeSmc(uint64_t seconds);

// What happens to the machine from outside: a key takes another value, and the SMC says so with the
// upper half of a notice, if it has been told to.
void changeKey(uint32_t name, uint32_t value);
void notice(uint32_t what);

// When the power of the wireless card was turned on, as `nanoseconds` has it, or zero if it is off.
uint64_t wirelessPoweredSince();

// Whether the HDMI port and the chip that makes HDMI for it have power.
bool convertsToHdmi();

// Whether a register is its mailbox's or in its memory. A mailbox's messages are read and written
// 64 bits at a time, and everything else 32.
bool isSmc(uint64_t address);
uint64_t readSmc(uint64_t address, bool wide);
void writeSmc(uint64_t address, uint64_t value, bool wide);

// Turns the machine off, or restarts it, once the time has come after it was told to. To be called
// whenever some processor arrives in the monitor.
void checkSmc();
} // namespace desktop::macmodel

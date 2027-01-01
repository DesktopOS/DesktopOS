/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the power chip
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// The laptop's power chip and the controller of the bus it is on, of which there are the values
// that say how the machine last started and is about to stop.
namespace desktop::macmodel {
bool isPowerChip(uint64_t address);
uint32_t readPowerChip(uint64_t address);
void writePowerChip(uint64_t address, uint32_t value);

// What to add to the SMC's clock for the time, in the clock's units and 48 bits long.
void setClockOffset(uint64_t offset);

// Whether the chip has the machine stay off once it stops. Stops the run unless it has been told
// that the machine stops in order and that the starts it counted as failures are done with.
bool staysOff();
} // namespace desktop::macmodel

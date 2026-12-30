/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the built-in keyboard and touchpad
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// The laptop's keyboard and touchpad, and what is between them and the processor: the power domains
// their controller needs, the two pin controllers they are wired to and the SPI controller they are
// behind. README.md says how a report is sent to them.
namespace desktop::macmodel {
// Whether a register is one of these devices'.
bool isInput(uint64_t address);
uint32_t readInput(uint64_t address);
void writeInput(uint64_t address, uint32_t value);

// The next character of what arrives on the board's serial port.
void takeCharacter(char character);
} // namespace desktop::macmodel

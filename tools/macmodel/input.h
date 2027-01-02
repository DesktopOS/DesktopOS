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

// The laptop's keyboard and touchpad, and what is between them and the processor: the two pin
// controllers they are wired to and the SPI controller they are behind. README.md says how a report
// is sent to them.
namespace desktop::macmodel {
// Whether a register is one of these devices'.
bool isInput(uint64_t address);
uint32_t readInput(uint64_t address);
void writeInput(uint64_t address, uint32_t value);

// Of a pin of the larger controller's: when it began to drive high, as `nanoseconds` has it, or
// zero if it does not, and which of the chip's functions it is connected to, zero being none.
uint64_t drivesHighSince(uint32_t pin);
uint32_t functionOf(uint32_t pin);

// When a pin of the smaller controller's that holds a device in reset while it is low began to
// drive high, or zero if it does not.
uint64_t resetReleasedSince(uint32_t pin);

// Notes that something else drives a pin of the larger controller's another way than it did.
void pinChanged();

// The next character of what arrives on the board's serial port.
void takeCharacter(char character);
} // namespace desktop::macmodel

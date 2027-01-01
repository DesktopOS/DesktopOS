/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Mac's power chip is told
 *   Desktop Devicetree Service
 **********************************************************/
#pragma once
#include "tree.h"

#include <base/system/systemcall.h>
#include <cstdint>

// The power chip of a Mac, on a bus of its own (SPMI). Most of what it holds sets the machine's
// voltages, so only four of its values can be written, and each only to say that a start went well
// or how the machine is about to stop. Those and what the clock is ahead of the SMC's are all that
// can be read. Everything else is refused here, whoever asks.
// Kept apart from the service so it can be tested on the build machine.
namespace desktop::devicetree {
// The registers of the bus's controller, each of 32 bits, by where they are in its window.
class ChipBus {
public:
  virtual ~ChipBus() = default;
  virtual uint32_t read(uint32_t at) = 0;
  virtual void write(uint32_t at, uint32_t value) = 0;
};

// kAccessDenied for a value that is not one of those, or is not to be set to what is asked.
// kTimedOut if the chip did not answer, and kUnexpected if its answer was not one to this.
SystemCallError readChip(ChipBus &bus, const ChipValue &which, uint64_t &value);

// Writes nothing if the value is what it is to be. The bits beside it in its byte stay as they are.
SystemCallError writeChip(ChipBus &bus, const ChipValue &which, uint8_t value);
} // namespace desktop::devicetree

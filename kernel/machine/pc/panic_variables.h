/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A panic's text in firmware variables
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

#include <kernel/memory.h>

// The end of the log, which a panic's report ends, kept in firmware variables for the next boot.
// See panic_variables.cpp and kernel/watchdog.md#the-panics-text.
namespace desktop::kernel::panicvariables {
// Builds the tables a panic calls the firmware through, given the runtime services table's
// physical address from the loader, or zero for none. Once, after the page database exists.
void prepare(physaddr_t runtime);

// Writes the end of the log into firmware variables, then halts. Called by a panic once the other
// processors have stopped; returns only when boot prepared nothing to write with.
void save();
} // namespace desktop::kernel::panicvariables

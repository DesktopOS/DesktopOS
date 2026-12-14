/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A panic's text in firmware variables
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// The end of the log, which a panic's report ends, kept in firmware variables for the next boot.
// See panic_variables.cpp and kernel/watchdog.md#the-panics-text.
namespace desktop::kernel::panicvariables {
// Writes the end of the log into firmware variables, then ends the panic (finishPanic). Called by a
// panic once the other processors have stopped; returns only when the firmware cannot be called.
void save();
} // namespace desktop::kernel::panicvariables

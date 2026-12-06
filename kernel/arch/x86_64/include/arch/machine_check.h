/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Machine check banks
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <kernel/kernel.h>

namespace desktop::kernel {
struct TrapFrame;

// Prints every machine check bank on this processor that holds an error and clears it, then has the
// banks report every error and turns the exception on. Called as each processor starts, so what a
// bank logged before a warm reset, such as a hang the hardware watchdog ended, is reported by the
// boot after, and as each wakes from a suspend to RAM, which loses all of it. The exception's gate
// must be installed. See kernel/watchdog.md#machine-checks.
void initializeMachineChecks();

// Panics for a machine check exception, with the errors every processor's banks hold and the frame
// of the processor whose error is the worst.
void panicMachineCheck(TrapFrame *frame) NoReturn;
} // namespace desktop::kernel

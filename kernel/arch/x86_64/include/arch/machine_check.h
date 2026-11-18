/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Machine check banks
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

namespace desktop::kernel {
// Prints every machine check bank on this processor that holds an error, and clears it. Called as
// each processor starts, so what a bank logged before a warm reset, such as a hang the hardware
// watchdog ended, is reported by the boot after. See kernel/watchdog.md#machine-checks.
void reportMachineChecks();
} // namespace desktop::kernel

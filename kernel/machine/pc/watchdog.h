/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The chipset's watchdog timer
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// What the PC's suspend needs of its hardware watchdog, beyond the portable calls in
// <kernel/power.h>. See watchdog.cpp.
namespace desktop::kernel {
// Stops the watchdog before the machine sleeps, and returns whether it was armed.
bool suspendWatchdog();

// Sets it up again after waking, if it was armed: sleeping may have reset the chipset.
void resumeWatchdog(bool armed);
} // namespace desktop::kernel

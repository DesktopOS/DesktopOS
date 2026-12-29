/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's watchdog timer (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

namespace desktop::kernel {
// Resets the machine by letting the watchdog run out at once. Returns if there is none, or if the
// reset did not come.
void resetThroughWatchdog();
} // namespace desktop::kernel

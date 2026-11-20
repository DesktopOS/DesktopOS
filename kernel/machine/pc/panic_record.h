/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The panic record in the clock's alarm
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// A record of whether the last boot panicked, kept in the real-time clock's alarm registers, which
// a reset leaves alone. See panic_record.cpp and kernel/watchdog.md#the-panic-record.
namespace desktop::kernel::panicrecord {
// Prints what the last boot recorded, then records that this one is running and has not panicked.
// Runs once at boot, before user space starts, since a program with the clock's ports (the ACPI
// service's AML) could otherwise interleave with the index it writes.
void report();
} // namespace desktop::kernel::panicrecord

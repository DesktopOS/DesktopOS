/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The clock page
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/time.h>
#include <kernel/pageset.h>

// The page programs read the clocks from without a system call. See ClockPage in
// common-include/base/system/time.h and kernel/time.md.
namespace desktop::kernel {

// What getMonotonicTicks and getRealtimeClock are made of: the counter, its ticks in a microsecond
// and the two offsets. Each port's time.cpp fills it.
void clockFigures(ClockPage &into);

// Rewrites the clock page once its figures changed, as setting the time and waking from sleep do.
// Nothing if no program has asked for it yet.
void clockPageChanged();

// The page, made on first request. At passive level, since making it allocates.
PagesetRef clockPage();
} // namespace desktop::kernel

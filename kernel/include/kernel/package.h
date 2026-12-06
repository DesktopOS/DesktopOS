/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Processor package state
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <cstddef>

namespace desktop {
struct SystemPackageIdleState;
struct SystemPackageInfo;
struct SystemProcessorTemperature;
} // namespace desktop

// The processor package's temperatures, limits and idle time. See kernel/package.md.
namespace desktop::kernel {

// What systemPackageInfo reports. Architecture-specific: kNoCall where the processor reports none
// of it, which is everywhere but Intel processors with a package temperature sensor.
SystemCallError readPackage(SystemPackageInfo &info);

// How long the package has spent in each idle state it has entered since it was powered on,
// shallowest first, writing at most kMaxPackageIdleStates. Returns how many, which is none but on
// Intel processors. Only x86-64 has it, for suspending to idle: it interrupts nobody, so it can be
// called with every other processor stopped.
size_t readPackageIdleStates(SystemPackageIdleState *states);

// Each processor's temperature, by processor number, writing at most `capacity`. Interrupts every
// processor and waits for them. Architecture-specific, as readPackage is.
SystemCallError readProcessorTemperatures(SystemProcessorTemperature *entries, size_t capacity,
                                          size_t &count);
} // namespace desktop::kernel

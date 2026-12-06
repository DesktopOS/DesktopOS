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
struct SystemPackageInfo;
struct SystemProcessorTemperature;
} // namespace desktop

// The processor package's temperatures, limits and idle time. See kernel/package.md.
namespace desktop::kernel {

// What systemPackageInfo reports. Architecture-specific: kNoCall where the processor reports none
// of it, which is everywhere but Intel processors with a package temperature sensor.
SystemCallError readPackage(SystemPackageInfo &info);

// Each processor's temperature, by processor number, writing at most `capacity`. Interrupts every
// processor and waits for them. Architecture-specific, as readPackage is.
SystemCallError readProcessorTemperatures(SystemProcessorTemperature *entries, size_t capacity,
                                          size_t &count);
} // namespace desktop::kernel

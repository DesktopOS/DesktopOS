/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Energy counters
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <cstddef>
#include <cstdint>

namespace desktop {
struct SystemCoreEnergy;
struct SystemEnergyInfo;
} // namespace desktop

// The processor's own count of the energy it used. See kernel/energy.md.
namespace desktop::kernel {

// The energy since boot of each part the processor counts, and each separately counted core's, as
// systemEnergyInfo reports them, writing at most `capacity` cores. Architecture-specific: kNoCall
// where the processor has no energy counters, which is everywhere but AMD family 17h and later and
// Intel processors with RAPL.
SystemCallError readEnergy(SystemEnergyInfo &info, SystemCoreEnergy *cores, size_t capacity,
                           size_t &count);

// Called on the processor that is switching when it goes from a thread to its idle thread
// (`toIdle`) or back. Folds its core's counter and the package-wide ones into their totals if a
// reading is due, recording their power under the power trace category, and while the processor is
// busy keeps a timer that reads them again. A no-op without energy counters, and on aarch64.
void energySwitch(bool toIdle, uint64_t now);
} // namespace desktop::kernel

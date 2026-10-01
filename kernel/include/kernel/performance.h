/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Performance states
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <base/system/systemcall.h>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {

// One processor's frequency governor. Only that processor reads or writes it, at timer level, so a
// timer interrupt cannot land in the middle of an update. See kernel/performance.md.
struct ProcessorPerformance {
  PerformanceState states[kMaxPerformanceStates] = {};
  unsigned count = 0;

  // The control register, the fastest state allowed (_PPC), and the state last asked for.
  uint32_t controlRegister = 0;
  unsigned limit = 0;
  unsigned current = 0;

  // The window busy time is measured over: when it started, the busy time in it so far, and when
  // the processor last left its idle thread, or zero while idle.
  uint64_t windowStart = 0;
  uint64_t busy = 0;
  uint64_t busySince = 0;

  // When the governor next looks while the processor stays busy, or zero.
  uint64_t due = 0;

  // What systemProcessorInfo reports.
  std::atomic_uint32_t reported{kNoPerformanceState};
  std::atomic_uint_fast64_t busyIn[kMaxPerformanceStates] = {};
};

// Gives processor `number` its states, as systemPerformanceStates describes them, after checking
// them against what this processor can do. Architecture-specific: aarch64 returns kNoCall.
SystemCallError setPerformanceStates(unsigned number, uint32_t controlRegister,
                                     const PerformanceState *states, size_t count, uint32_t limit);

// Called by the scheduler on the processor that is switching, when it goes from a thread to its
// idle thread (`toIdle`) or back. A no-op without states, and on aarch64.
void performanceSwitch(bool toIdle, uint64_t now);
} // namespace desktop::kernel

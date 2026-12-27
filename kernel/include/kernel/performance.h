/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

namespace desktop {
struct SystemPerformanceLevels;
}

namespace desktop::kernel {

// One processor's frequency governor. Only that processor reads or writes it, at timer level, so a
// timer interrupt cannot land in the middle of an update. See kernel/performance.md.
struct ProcessorPerformance {
  PerformanceState states[kMaxPerformanceStates] = {};
  unsigned count = 0;

  // The control register, the fastest state allowed (_PPC), the state the governor chose, and the
  // state last asked of the hardware: the fastest allowed while an interactive thread runs, and the
  // governor's choice otherwise.
  uint32_t controlRegister = 0;
  unsigned limit = 0;
  unsigned current = 0;
  unsigned applied = 0;

  // Whether the thread running is interactive.
  bool interactive = false;

  // The window busy time is measured over: when it started, the busy time in it so far, the work
  // done in it (busy microseconds times MHz, since the frequency can change within a window), and
  // when the processor last left its idle thread or changed state, or zero while idle.
  uint64_t windowStart = 0;
  uint64_t busy = 0;
  uint64_t work = 0;
  uint64_t busySince = 0;

  // When the governor next looks while the processor stays busy, or zero.
  uint64_t due = 0;

  // What systemProcessorInfo reports.
  std::atomic_uint32_t reported{kNoPerformanceState};
  std::atomic_uint_fast64_t busyIn[kMaxPerformanceStates] = {};

  // Set where the processor chooses its own frequency (Intel's HWP), which replaces the governor
  // above: its lowest, guaranteed and highest performance levels, and the request last written,
  // whose low 32 bits systemProcessorInfo reports. See kernel/performance.md.
  bool hardware = false;
  uint8_t lowest = 0;
  uint8_t guaranteed = 0;
  uint8_t highest = 0;
  uint64_t request = 0;
  std::atomic_uint32_t reportedRequest{0};

  // The active (APERF) and reference (MPERF) cycle counters as last read, and their advance since
  // boot, which systemProcessorInfo reports. Read where the processor starts and stops being busy.
  bool countsCycles = false;
  uint64_t lastActive = 0;
  uint64_t lastReference = 0;
  std::atomic_uint64_t activeCycles{0};
  std::atomic_uint64_t referenceCycles{0};
};

// Gives processor `number` its states, as systemPerformanceStates describes them, after checking
// them against what this processor can do. Architecture-specific: aarch64 returns kNoCall.
SystemCallError setPerformanceStates(unsigned number, uint32_t controlRegister,
                                     const PerformanceState *states, size_t count, uint32_t limit);

// Called on the processor that is switching when it goes from a thread to its idle thread
// (`toIdle`) or back, or when the running thread's interactivity changes: by the scheduler, and by
// a thread changing its own latency class. A no-op without states, and on aarch64.
void performanceSwitch(bool toIdle, bool interactive, uint64_t now);

// Sets how every processor trades speed for power, as systemPerformancePreference describes.
// Architecture-specific: aarch64 returns kNoCall.
SystemCallError setPerformancePreference(PerformancePreference preference);

// What systemPerformanceLevels reports, at most `capacity` processors, their count in `count`.
// Interrupts every processor. Architecture-specific: aarch64 returns kNoCall.
SystemCallError readPerformanceLevels(SystemPerformanceLevels *entries, size_t capacity,
                                      size_t &count);

// The frequency the reference cycle counter (MPERF) counts at, in MHz, or zero where the processor
// has none.
uint32_t referenceCycleMegahertz();
} // namespace desktop::kernel

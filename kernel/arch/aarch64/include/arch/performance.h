/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Processor speed and idle
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/boot.h>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/boot.h>

// What aarch64 processors run at and how they idle, as far as the machine's devicetree says.
namespace desktop::kernel {
// What a cluster of processors can run at, by the devicetree.
struct SpeedDescription {
  uint32_t identifier = 0;
  boot::MemoryRange registers;

  // Fastest first, where each state's `control` is its level in the cluster's registers. `count` is
  // how many there are, which can be more than fit.
  PerformanceState states[kMaxPerformanceStates] = {};
  unsigned count = 0;

  // The fastest state every processor of the cluster can keep up at once.
  unsigned sustained = 0;
};

// Gives every processor its kind and capacity for placement where there are several kinds, and has
// the kernel choose the speed of each cluster whose registers it knows. Once every processor has
// started. See kernel/performance.md#clusters.
void initializePerformance(const boot::ProcessorDescription *processors, size_t count,
                           const SpeedDescription *speeds, size_t speedCount);

// The frequency governor's part of the timer interrupt: judges how busy the processor has been if
// its look is due, and returns when it next wants to look, or kNoDeadline.
uint64_t performanceTimer(uint64_t now);

// Lets the processors that have it use Apple's deeper wait for an interrupt. See kernel/idle.md.
void initializeIdle(const boot::ProcessorDescription *processors, size_t count);

#ifdef DBG
// Checks that a busy processor's cluster comes to run at its fastest state.
void performanceSelfTest();
#endif
} // namespace desktop::kernel

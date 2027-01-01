/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Frequency choice
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <desktop/types.h>

// How fast a processor should run, from how busy it has been. Arithmetic only, so it is tested on
// the build machine (kernel/kernel/governor_test.cpp). See kernel/performance.md.
namespace desktop::kernel::governor {

// How often a busy processor looks again, and the shortest window worth judging when it goes idle.
// Shorter windows react faster and cost a timer interrupt each; these are Linux's ondemand defaults
// in spirit, not measured here.
inline constexpr uint64_t kSamplePeriod = 20000;
inline constexpr uint64_t kShortestWindow = 5000;

// Busy above this share of a window takes the fastest allowed state. Below it, the slowest state
// that would have been busy at most this share.
inline constexpr uint64_t kTargetPercent = 80;

// The window one processor's busy time is measured over.
struct Window {
  uint64_t start = 0;

  // The busy time in it so far, and the work done in it: busy microseconds times MHz, since the
  // frequency can change within a window.
  uint64_t busy = 0;
  uint64_t work = 0;

  // When the processor last left its idle thread or changed frequency, or zero while idle.
  uint64_t busySince = 0;

  constexpr void restart(uint64_t now) {
    start = now;
    busy = 0;
    work = 0;
  }

  // Charges the busy time since busySince, spent at `frequency`, and starts counting again from
  // `now`. Returns how much that was, which is nothing while idle.
  constexpr uint64_t charge(uint64_t now, uint32_t frequency) {
    if (!busySince || (now <= busySince)) {
      return 0;
    }
    auto elapsed = now - busySince;
    busy += elapsed;
    work += elapsed * frequency;
    busySince = now;
    return elapsed;
  }

  // The processor leaves its idle thread. A window that began long before is mostly idle time that
  // says nothing about the work starting now.
  constexpr void begin(uint64_t now) {
    if (now - start >= kSamplePeriod) {
      restart(now);
    }
    busySince = now;
  }

  // Whether the window is long enough to be worth judging as the processor goes idle.
  constexpr bool worthJudging(uint64_t now) const { return now - start >= kShortestWindow; }

  // Which of `count` states, fastest first, the window ending now calls for, none faster than
  // `limit`. Starts a new window. Everything up to now has been charged.
  constexpr unsigned judge(const PerformanceState *states, unsigned count, unsigned limit,
                           uint64_t now) {
    auto elapsed = now - start;
    auto target = limit;
    if (elapsed && (std::min(busy, elapsed) * 100 < elapsed * kTargetPercent)) {
      // The frequency at which this window's work would have kept the processor busy for the target
      // share of it. The slowest state at least that fast.
      auto needed = work * 100 / (elapsed * kTargetPercent);
      for (auto state = count; state-- > limit;) {
        if (states[state].frequency >= needed) {
          target = state;
          break;
        }
      }
    }
    restart(now);
    return target;
  }
};
} // namespace desktop::kernel::governor

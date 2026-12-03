/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Idle state choice
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <desktop/types.h>

// Which idle state a processor enters, from the states' exit latencies, how long until its next
// timer and how long its recent idle periods lasted. Arithmetic only, so it is tested on the build
// machine (kernel/kernel/idlechoice_test.cpp). See kernel/idle.md#choosing-a-state.
namespace desktop::kernel::idle {

// How many times its exit latency an idle period must last for a state past the first to pay for
// itself: the target residency Linux's intel_idle gives the states it reads from _CST
// (intel_idle_acpi_cst_extract), so on the XPS 13 the 381 and 3144 us Linux reported for exit
// latencies of 127 and 1048 us. Linux's acpi_idle, which AMD processors use, takes twice. Nothing
// measured here chose either.
inline constexpr uint64_t kResidencyFactor = 3;

// How many recent idle periods are kept, and how many of them may have been shorter than a state's
// residency for it still to be chosen: fewer than half, so periods that alternate between long and
// short, as a device reporting at a steady rate makes them, keep the processor out of the states
// only the long ones would pay for.
inline constexpr unsigned kPeriods = 8;
inline constexpr unsigned kShortPeriodLimit = 3;

// When recent periods rule out a state the next timer would leave time for, the processor is woken
// after this many times that state's residency to choose again. Each such wake is a long period in
// the history, so a burst of short periods costs a few of these before the processor goes deep,
// rather than the whole quiet stretch that follows the burst. Linux keeps its tick for the same
// reason. At least kMinimumPromotion microseconds, so a state with a tiny latency cannot turn this
// into an interrupt every few microseconds.
inline constexpr uint64_t kPromotionFactor = 2;
inline constexpr uint64_t kMinimumPromotion = 1000;

// No timer is armed.
inline constexpr uint64_t kNoTimer = UINT64_MAX;

// The microseconds an idle period must last for `state`, past the first, to be worth entering.
constexpr uint64_t residency(const IdleState &state) {
  return uint64_t{state.exitLatency} * kResidencyFactor;
}

// A processor's last kPeriods idle periods, in microseconds. A period that was not measured, such
// as a halt, counts as long, as does every period of a new history.
class History {
public:
  static constexpr uint32_t kUnmeasured = UINT32_MAX;

  constexpr History() { clear(); }

  constexpr void clear() {
    periods_.fill(kUnmeasured);
    next_ = 0;
  }

  constexpr void record(uint64_t microseconds) {
    periods_[next_] = static_cast<uint32_t>(std::min<uint64_t>(microseconds, kUnmeasured));
    next_ = (next_ + 1) % kPeriods;
  }

  // How many of the periods lasted less than `microseconds`.
  constexpr unsigned shorterThan(uint64_t microseconds) const {
    return static_cast<unsigned>(std::count_if(
        periods_.begin(), periods_.end(), [&](uint32_t period) { return period < microseconds; }));
  }

private:
  std::array<uint32_t, kPeriods> periods_{};
  unsigned next_ = 0;
};

struct Choice {
  // The state to enter, an index into the table.
  unsigned state = 0;

  // Microseconds from now after which to wake and choose again, or zero for no such wake.
  uint64_t promoteAfter = 0;
};

// The deepest of the `count` states, shallowest first, that both the next timer, `available`
// microseconds away (kNoTimer for none), leaves time for and recent periods suggest this one will
// last for, with a wake to choose again where only the history ruled out a deeper one.
constexpr Choice choose(const IdleState *states, unsigned count, uint64_t available,
                        const History &history) {
  if (count <= 1) {
    return {};
  }

  auto timed = count - 1;
  while ((timed > 0) && (available < residency(states[timed]))) {
    --timed;
  }
  auto state = timed;
  while ((state > 0) && (history.shorterThan(residency(states[state])) > kShortPeriodLimit)) {
    --state;
  }
  if (state == timed) {
    return {state, 0};
  }

  auto wait = std::max(residency(states[timed]) * kPromotionFactor, kMinimumPromotion);
  return {state, (available > wait) ? wait : 0};
}
} // namespace desktop::kernel::idle

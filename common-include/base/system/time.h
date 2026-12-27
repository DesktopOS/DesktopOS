/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Clock system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stdint.h>

// In desktop rather than desktop::base, like Handle: both sides of a call use it, and the generated
// kernel handlers in desktop::kernel::syscall would not find names in desktop::base.
namespace desktop {

// The clocks clockGet reads. The values match mlibc's <abi-bits/clockid_t.h> for the two clocks
// that exist, so the C library passes a program's CLOCK_REALTIME or CLOCK_MONOTONIC straight
// through.
enum class Clock : uint32_t {
  // Time since the epoch, which clockSet changes.
  kRealtime = 0,

  // Time since boot, not counting time asleep. Never set, so durations and deadlines use it.
  kMonotonic = 1,
};

// Every call that waits takes a deadline: a reading of the monotonic clock, in nanoseconds, after
// which it stops waiting and returns kTimedOut. A deadline that has already passed, zero included,
// asks for an answer without waiting, and that answer is kTimedOut too when there is nothing to
// take. A deadline is never answered early. It may be answered late by the calling thread's default
// slack (kDefaultSlack in timer.h), which is near zero for an interactive thread and larger for a
// background one, and by up to a microsecond, which is what the kernel's timers count in, as well
// as however long the waiter then takes to run.
//
// Absolute rather than a timeout so a caller waiting in a loop, as for a spurious wakeup or a
// packet it did not want, waits again with the same value rather than working out what remains.
// <base/clock.h> gives C++ callers a std::chrono clock for it.
//
// kDeadlineNever never passes: the wait lasts until it is satisfied.
inline constexpr uint64_t kDeadlineNever = UINT64_MAX;

// The counter a clock page's figures apply to, which a program reads itself.
enum class ClockSource : uint32_t {
  // None a program can read: clockGet traps.
  kNone = 0,

  // x86-64's time-stamp counter, rdtscp.
  kTimeStampCounter = 1,

  // aarch64's virtual counter, CNTVCT_EL0, after an isb.
  kVirtualCounter = 2,
};

// What the clocks are made of, which the kernel keeps in one page every program may map read-only
// (clockPage), so that reading a clock costs no system call: the monotonic clock in microseconds is
// counterMicroseconds of the counter plus `counterOffset`, and the real-time clock that plus
// `realtimeOffset`, which is what the kernel computes too. The kernel makes `sequence` odd while it
// changes the rest, as setting the time and waking from sleep do, so a reader reads it before and
// after and tries again if it was odd or changed. See kernel/time.md.
struct ClockPage {
  uint32_t sequence;

  // A ClockSource, as its integer, which atomic loads and stores take.
  uint32_t source;

  // The counter's rate, in hertz, and as counterMicroseconds takes it.
  uint64_t frequency;
  uint64_t multiplier;

  // In counts, and in microseconds.
  uint64_t counterOffset;
  uint64_t realtimeOffset;
};

// The whole microseconds in `counts` of a counter, each of which takes `multiplier` 2^-64ths of
// one. The one conversion, so that the kernel and a program read the same time from a count.
constexpr uint64_t counterMicroseconds(uint64_t counts, uint64_t multiplier) {
  return static_cast<uint64_t>((static_cast<unsigned __int128>(counts) * multiplier) >> 64);
}
} // namespace desktop

namespace desktop::base {

// Reads a clock, in nanoseconds: since the epoch for kRealtime, since boot for kMonotonic. The
// clocks advance a microsecond at a time. A value that names no Clock returns kInvalid. Answered by
// the base library from the clock page (clockPage) without trapping, where the machine's counter
// can be read from a program.
LibrarySystemCall SystemCallError clockGet(Clock clock, uint64_t *nanoseconds);

// A read-only handle to the clock page (ClockPage), one page that every program shares and the
// kernel keeps current. Needs no authority: it says only what the clocks already say.
SystemCall SystemCallError clockPage(PagesetHandle *page);

// Sets the real-time clock to `nanoseconds` since the epoch, at microsecond precision. The
// monotonic clock and every timer are unaffected. The machine's battery-backed clock is not
// written, so the next boot starts from it again.
//
// Returns kAccessDenied without SystemRights::kSetClock.
SystemCall SystemCallError clockSet(SystemHandle system, uint64_t nanoseconds);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/time.calls.h>

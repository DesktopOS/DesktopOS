/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Lockup watchdog
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <cstdint>

// Notices a processor that has stopped scheduling, and keeps the machine's hardware watchdog from
// resetting a machine that has not. See kernel/watchdog.md.
namespace desktop::kernel {
struct TrapFrame;
enum class Irql : uint64_t;

// One processor's part. `due`, `stuck` and `switched` belong to that processor, at timer level;
// the rest are read by the other processors and the watchdog thread.
struct ProcessorLockup {
  // When this processor next checks on itself, or zero while it is idle, which needs no checking.
  uint64_t due = 0;

  // Whether it is checked: while it runs a thread, and while it runs deferred calls from idle.
  // Written with release after `checkedAt`, so a reader that sees it set sees a recent check.
  std::atomic_bool watched{false};

  // Checks in a row that found it at dispatch level or above, with no switch since the check
  // before, and the processor's quantumStart at the last check, which a switch changes.
  unsigned stuck = 0;
  uint64_t switched = 0;

  // Checks made, and when the last was. The other busy processors take one running a thread whose
  // last check is too old, and the watchdog thread one whose count and quantumStart have both
  // stopped, as one that no longer takes interrupts.
  std::atomic_uint64_t checks{0};
  std::atomic_uint64_t checkedAt{0};

  // The `checkedAt` of the silence last warned about, so one silence is warned about once however
  // many processors notice it, and a later one again.
  std::atomic_uint64_t silenceWarned{0};

  // What that warning found the processor running, for a hard lockup's panic, which cannot look it
  // up: the text, and the running process ID it describes, published after it, or kNotDescribed,
  // which is no process's ID nor kIdleProcessor.
  static constexpr uint64_t kNotDescribed = ~uint64_t{0} - 1;
  std::atomic_uint64_t describedProcess{kNotDescribed};
  char described[128] = {};
};

// Called on the processor that is switching when it goes from a thread to its idle thread
// (`toIdle`) or back. A processor running a thread checks itself every few seconds; an idle one is
// not woken for it.
void lockupSwitch(bool toIdle, uint64_t now);

// Called around a processor's deferred calls, which can run on an idle processor and hang there as
// well as on a busy one. lockupWake starts checking an idle processor, and says whether it did;
// lockupRest, called with that answer, stops again once the calls are done.
bool lockupWake();
void lockupRest(bool woke);

// Called by the timer interrupt, at timer level, with the level the code it interrupted ran at.
// Makes the check if one is due: panics with `frame` if this processor has spent too many checks
// in a row at dispatch level or above without switching, and panics if another processor running a
// thread has gone too long without a check of its own, after warning of either partway there.
// Returns when the next check is due, or kNoDeadline while the processor is idle.
uint64_t lockupTimer(Irql interrupted, TrapFrame *frame, uint64_t now);

// Has the watchdog thread report every thread and panic unless this is called again within
// kUserWatchSeconds, or stops it with false. Stops too once `process`, the caller's, has ended. For
// a machine whose user space stops while the kernel still schedules, which no other check notices
// (kernel/watchdog.md#a-stopped-user-space).
constexpr uint64_t kUserWatchSeconds = 30;
void watchUserSpace(bool watch, uint64_t process);

// Starts the watchdog thread, which notices a processor that no longer takes interrupts, and arms
// the machine's hardware watchdog, which that thread pets. Called once, before user space starts.
void startLockupWatchdog();
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Clock system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

#include <kernel/processor.h>
#include <kernel/system.h>

// The kernel side of common-include/base/system/time.h.
namespace desktop::kernel::syscall {

SystemCallError clockGet(Clock clock, uint64_t *nanoseconds) {
  uint64_t microseconds;

  switch (clock) {
  case Clock::kRealtime:
    microseconds = getRealtimeClock();
    break;

  case Clock::kMonotonic:
    microseconds = getMonotonicTicks();
    break;

  default:
    return SystemCallError::kInvalid;
  }

  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, nanoseconds)) {
    return SystemCallError::kFault;
  }

  // 2^64 nanoseconds is over five centuries, from the epoch or from boot.
  uint64_t value = microseconds * 1000;
  space.copyIn(nanoseconds, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

int64_t timeoutFor(uint64_t deadline) {
  if (deadline == kDeadlineNever) {
    return -1;
  }

  auto due = microsecondsFor(deadline);
  auto now = getMonotonicTicks();
  if (due <= now) {
    return 0;
  }

  // At most 2^64 / 1000 microseconds, which an int64_t holds.
  return static_cast<int64_t>(due - now);
}

SystemCallError clockSet(SystemHandle system, uint64_t nanoseconds) {
  SystemRights rights;
  if (!currentProcess()->handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kSetClock)) {
    return SystemCallError::kAccessDenied;
  }

  setRealtimeClock(nanoseconds / 1000);
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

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

SystemCallError clockGet(long clock, uint64_t *seconds, uint64_t *nanoseconds) {
  uint64_t microseconds;

  switch (clock) {
  case kSystemCallClockRealtime:
    microseconds = getRealtimeClock();
    break;

  case kSystemCallClockMonotonic:
    microseconds = getMonotonicTicks();
    break;

  default:
    return SystemCallError::kInvalid;
  }

  auto &space = currentProcess()->addressSpace();
  uint64_t whole = microseconds / 1000000;
  uint64_t rest = (microseconds % 1000000) * 1000;

  // Validate both separate output pointers before writing either result.
  if (!isWritable(space, seconds) || !isWritable(space, nanoseconds)) {
    return SystemCallError::kAccess;
  }

  space.copyIn(seconds, &whole, sizeof(whole));
  space.copyIn(nanoseconds, &rest, sizeof(rest));
  return SystemCallError::kSuccess;
}

SystemCallError clockSet(SystemHandle system, uint64_t seconds, uint64_t nanoseconds) {
  SystemRights rights;
  if (!currentProcess()->handles().lookup<System>(slotOf(system), rights)) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kSetClock)) {
    return SystemCallError::kAccess;
  }

  // Bounded so the product below cannot wrap: 2^64 microseconds is over half a million years.
  if ((nanoseconds >= 1000000000) || (seconds > (UINT64_MAX / 1000000 - 1))) {
    return SystemCallError::kInvalid;
  }

  setRealtimeClock(seconds * 1000000 + nanoseconds / 1000);
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

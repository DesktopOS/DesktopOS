/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Clock system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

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
} // namespace desktop::kernel::syscall

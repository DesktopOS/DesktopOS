/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Clock system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <private/kernel.h>
#include <private/process.h>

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

  if (!isUserRange(seconds, sizeof(*seconds)) || !isUserRange(nanoseconds, sizeof(*nanoseconds))) {
    return SystemCallError::kAccess;
  }

  auto root = currentPcb()->currentProcess->getPageDirectory();
  uint64_t whole = microseconds / 1000000;
  uint64_t rest = (microseconds % 1000000) * 1000;

  // The two halves are written separately because they are separate pointers; a caller passing one
  // good and one bad gets the error and a partly written result, which is what a bad pointer earns.
  if (!userPhysicalAddress(root, seconds) || !userPhysicalAddress(root, nanoseconds)) {
    return SystemCallError::kAccess;
  }

  copyToUserAddressSpace(root, seconds, &whole, sizeof(whole));
  copyToUserAddressSpace(root, nanoseconds, &rest, sizeof(rest));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

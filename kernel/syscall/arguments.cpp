/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   System call argument conventions
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/processor.h>

// The conventions common-include/base/system/systemcall.h and time.h describe for every call, in
// one place rather than restated by each handler.
namespace desktop::kernel::syscall {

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

SystemCallError readCapacity(AddressSpace &space, size_t *count, size_t limit, size_t &capacity) {
  // Copied out of user memory so the value checked is the value used; another thread of the caller
  // could change it after the check.
  if (!isWritable(space, count) || !space.copyOut(&capacity, count, sizeof(capacity))) {
    return SystemCallError::kFault;
  }

  if (!capacity) {
    return SystemCallError::kInvalid;
  }

  capacity = std::min(capacity, limit);
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

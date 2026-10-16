/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   I/O port system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/system.h>

// The kernel side of common-include/base/system/ioport.h.
namespace desktop::kernel::syscall {

SystemCallError ioPortsGrant(SystemHandle system, uint32_t base, uint32_t count) {
  auto &caller = *currentProcess();

  SystemRights rights;
  auto authority = caller.handles().lookup<System>(slotOf(system), rights);
  if (!authority) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, SystemRights::kGrantIoPorts)) {
    return SystemCallError::kAccessDenied;
  }

  // I/O addresses are 16 bits, so a range that does not fit is refused rather than clamped.
  if (!count || (uint64_t{base} + count > 0x10000)) {
    return SystemCallError::kInvalid;
  }

  // Validate the request before checking what the machine supports, so a bad handle or range gets
  // the same error on every architecture. Only the grant itself needs an I/O space.
#ifndef __x86_64__
  return SystemCallError::kNoCall;
#else
  if (!caller.grantIoPorts(base, count)) {
    return SystemCallError::kOutOfBounds;
  }

  return SystemCallError::kSuccess;
#endif
}
} // namespace desktop::kernel::syscall

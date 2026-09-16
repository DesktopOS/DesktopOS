/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
    return SystemCallError::kAccess;
  }

  // An I/O address is sixteen bits, so a range that does not fit is a caller describing ports no
  // machine has rather than a number to clamp.
  if (!count || (uint64_t{base} + count > 0x10000)) {
    return SystemCallError::kInvalid;
  }

  // What the caller asked for is answered before what the machine can do, so that a program gets
  // the same answer to a bad handle or a bad range wherever it runs. Only the grant itself needs an
  // I/O space to mean anything.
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

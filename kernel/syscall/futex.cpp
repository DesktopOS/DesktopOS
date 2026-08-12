/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Futex system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/futex.h>

// The kernel side of common-include/base/system/futex.h.
namespace desktop::kernel::syscall {
namespace {

// The word's physical address, or zero if the caller did not name one it may use.
//
// Writable rather than readable, though nothing here writes it: a futex is the contended path of a
// lock, and a caller handing over memory it could not have changed is one whose word nobody was
// ever going to be able to move. Asking also produces the page a reservation promised, which is
// what makes the address below one that exists.
physaddr_t keyOf(AddressSpace &space, int *address) {
  // Four byte alignment, because a word straddling two pages has two physical addresses and neither
  // of them names the whole of it.
  if ((reinterpret_cast<uintptr_t>(address) % sizeof(int)) || !isWritable(space, address)) {
    return 0;
  }

  return space.physicalAddress(address);
}
} // namespace

SystemCallError futexWait(int *address, int expected, int64_t timeout) {
  if (timeout < -1) {
    return SystemCallError::kInvalid;
  }

  auto &space = currentProcess()->addressSpace();
  auto key = keyOf(space, address);
  if (!key) {
    return SystemCallError::kAccess;
  }

  // The kernel's own mapping of the page, because the check has to happen under the lock a waker
  // takes and reaching user memory through the caller's mapping can fault.
  auto *value = static_cast<const int *>(physicalAddressToVirtual(key));
  return kernel::futexWait(key, value, expected, timeout);
}

SystemCallError futexWake(int *address, size_t count) {
  auto &space = currentProcess()->addressSpace();
  auto key = keyOf(space, address);
  if (!key) {
    return SystemCallError::kAccess;
  }

  kernel::futexWake(key, count);
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

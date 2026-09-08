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

// How many times a wait that lost the word's page between touching it and locking it starts over.
//
// More than one because reclamation taking a page away is ordinary and the page has to be produced
// again before the word can be read. A bound because a page that keeps going away is one something
// is taking apart as fast as this puts it back, and reporting the pointer is then the honest
// answer. The same shape as AddressSpace::copyIn's retry, for the same reason.
constexpr unsigned kResolveAttempts = 4;
} // namespace

SystemCallError futexWait(int *address, int expected, int64_t timeout) {
  if (timeout < -1) {
    return SystemCallError::kInvalid;
  }

  auto &space = currentProcess()->addressSpace();
  FutexWaiter waiter;
  auto queued = false;

  for (unsigned attempt = 0; !queued && (attempt < kResolveAttempts); ++attempt) {
    // Outside the lock the word is read under, because producing the page takes that same lock.
    // Asking also produces the page a reservation promised, which is what makes the word below one
    // that exists.
    if (!isWritable(space, address)) {
      return SystemCallError::kAccess;
    }

    AddressSpace::FutexWord word(space, address);
    if (!word) {
      continue;
    }

    if (auto error = futexEnqueue(waiter, word.key(), word.value(), expected, timeout);
        error != SystemCallError::kSuccess) {
      return error;
    }

    queued = true;
  }

  if (!queued) {
    return SystemCallError::kAccess;
  }

  // Parked with the region lock given up: the page the word is on matters only until the word has
  // been read, and the key the waiter carries names the word rather than the frame it was read
  // from.
  return futexPark(waiter, timeout);
}

SystemCallError futexWake(int *address, size_t count) {
  FutexKey key;
  if (!currentProcess()->addressSpace().futexKey(address, key)) {
    return SystemCallError::kAccess;
  }

  kernel::futexWake(key, count);
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

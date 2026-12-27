/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Futex system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/futex.h>

// The kernel side of common-include/base/system/futex.h.
namespace desktop::kernel::syscall {
namespace {

// How many times a wait restarts after losing the word's page between touching it and locking it.
//
// More than once, since reclaim removing a page is normal and the page must be produced again.
// Bounded, since a page that keeps disappearing is being torn down as fast as it is restored, and
// reporting a bad pointer is then correct. Same approach as AddressSpace::copyIn's retry.
constexpr unsigned kResolveAttempts = 4;

// Both waits. `owner` is the ID of the thread holding what the word stands for, or zero.
SystemCallError wait(int *address, int expected, uint64_t deadline, uint64_t owner) {
  auto timeout = timeoutFor(deadline);

  auto &space = currentProcess()->addressSpace();
  FutexWaiter waiter;
  auto queued = false;

  for (unsigned attempt = 0; !queued && (attempt < kResolveAttempts); ++attempt) {
    // Outside the lock the word is read under, since producing the page takes the same lock. This
    // also produces a page the reservation promised but had not yet provided. Only read: waiting
    // never writes the word, and a read-only mapping of a page another process writes, such as a
    // GPU context's progress page, is waited on as its writer's mapping is woken.
    if (!isReadable(space, address, sizeof(int))) {
      return SystemCallError::kFault;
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
    return SystemCallError::kFault;
  }

  // Parked with the region lock released: the page only matters until the word is read, and the key
  // identifies the word rather than its frame.
  //
  // The owner is looked up once queued, so a word that has changed costs nothing more. It is only
  // looked for in this process, whose threads already run at the levels its own can be raised to.
  return futexPark(waiter, timeout, owner ? currentProcess()->findThread(owner) : ThreadRef());
}
} // namespace

SystemCallError futexWait(int *address, int expected, uint64_t deadline) {
  return wait(address, expected, deadline, 0);
}

SystemCallError futexWaitOwned(int *address, int expected, uint64_t deadline, uint64_t owner) {
  return wait(address, expected, deadline, owner);
}

SystemCallError futexWake(int *address, size_t count) {
  FutexKey key;
  if (!currentProcess()->addressSpace().futexKey(address, key)) {
    return SystemCallError::kFault;
  }

  kernel::futexWake(key, count);
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

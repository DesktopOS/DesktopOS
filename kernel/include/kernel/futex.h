/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Futexes
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <boost/intrusive/slist.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/memory.h>
#include <kernel/spinlock.h>

namespace desktop::kernel {
class Thread;

// A thread parked on a word, living in the frame of the call that parked it. Nothing is allocated
// to wait: a thread reaching here has already lost a compare and exchange, and a lock built on
// something that could fail to wait is not a lock.
struct FutexWaiter : public boost::intrusive::slist_base_hook<> {
  physaddr_t key;
  Thread *thread;
};

// Parks the current thread until wake or timeout, checking `expected` before parking.
// The physical-address key makes shared mappings use the same wait queue.
// This requires the backing frame to remain stable while waiters use it; the syscall
// path currently resolves a writable page without retaining a pin.
SystemCallError futexWait(physaddr_t key, const int *value, int expected, int64_t timeout);

// Wakes up to `count` threads parked on the word at `key`.
void futexWake(physaddr_t key, size_t count);
} // namespace desktop::kernel

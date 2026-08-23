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

// Parks the current thread on the word at `key` until it is woken or the timeout passes. The value
// is checked against `expected` before parking, through the kernel's own mapping of the page, so
// that a wake that happened between the caller's failed exchange and this is not missed.
//
// The key is the physical address of the word rather than the address the caller named. Two
// processes with the same page mapped at different addresses are contending for the same word, and
// a key that could not say so would give each of them a queue the other never looks at -- which is
// a program that hangs rather than one that reports an error.
//
// This rests on a page's physical address not changing while it is mapped. Nothing moves one today:
// there is no swapping, no page migration, and the copy a private mapping takes is taken when the
// mapping is made rather than on a later write. Whoever adds any of those has to key these
// differently.
SystemCallError futexWait(physaddr_t key, const int *value, int expected, int64_t timeout);

// Wakes up to `count` threads parked on the word at `key`.
void futexWake(physaddr_t key, size_t count);
} // namespace desktop::kernel

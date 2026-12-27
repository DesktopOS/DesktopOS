/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Futexes
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <boost/intrusive/slist.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/process.h>

namespace desktop::kernel {
// Identifies the queue a word belongs to by what backs its page and where the word is in it: a
// pageset and byte offset for shareable memory, an address space and user address for private
// memory. So every mapping of one shared word reaches one queue however each process placed it, and
// processes cannot collide over private memory.
//
// Not the physical frame. A frame is only where the page is kept right now: compression frees it
// and expansion allocates another, so a waiter and waker keyed by frame could miss each other, and
// unrelated words could collide once a freed frame is reused.
//
// The owner is only an identifier and is never dereferenced. A waiter whose mapping disappears
// while parked stays on a queue nothing will name again and leaves through its timeout. The same
// happens when its span is replaced: vmarAlloc over a pageset mapping turns shared memory private,
// and the word is then keyed the other way.
struct FutexKey {
  uintptr_t owner;
  uintptr_t offset;

  bool operator==(const FutexKey &other) const = default;
};

// A thread parked on a word, stored in the frame of the call that parked it. Waiting allocates
// nothing: the thread has already lost a compare-and-exchange, and a lock whose wait could fail is
// not a lock.
//
// Linked exactly while queued. A waker unlinks it under the bucket lock and keeps its own reference
// to the thread's semaphore, so a waiter that finds itself unlinked was taken by a wake, and may
// return without waiting for the waker to finish signalling.
struct FutexWaiter : public boost::intrusive::slist_base_hook<> {
  FutexKey key;
  Thread *thread;
  uint64_t joined;
};

// Queues the current thread on `key`. Only kSuccess queues it, so only then does the caller go on
// to futexPark. kNotReady means the word does not hold `expected`; kTimedOut means it does but the
// timeout is zero. A zero-timeout wait must never join the queue even briefly: a wake counts the
// threads it takes, and one spent on a thread that was only checking is one a real waiter misses.
//
// `value` is a kernel mapping of the word; the caller holds whatever keeps its frame in place
// (AddressSpace::FutexWord). That may be released as soon as this returns.
SystemCallError futexEnqueue(FutexWaiter &waiter, const FutexKey &key, const int *value,
                             int expected, int64_t timeout);

// Blocks until woken or timed out, removing the waiter from the queue on the way out. Every waiter
// futexEnqueue queued reaches this with nothing held, since it sleeps. kSuccess may be a spurious
// wake: a wake that took this thread from an earlier wait just as that wait timed out signals late.
// `owner`, if there is one, is raised to this thread's level meanwhile (Thread::Donation).
SystemCallError futexPark(FutexWaiter &waiter, int64_t timeout, ThreadRef owner);

// Wakes up to `count` threads parked on `key`, of those queued when the call began.
void futexWake(const FutexKey &key, size_t count);
} // namespace desktop::kernel

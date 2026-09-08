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

namespace desktop::kernel {
class Thread;

// The name of the queue a word belongs to: what backs the page the word is on, and where in that
// the word is. A pageset and a byte offset for memory that can be shared, an address space and a
// user address for memory that cannot -- so every mapping of one shared word reaches one queue
// however each process placed it, and two processes cannot collide over private memory.
//
// Not the frame the page is on. A frame is where a page is kept at the moment rather than what the
// page is: compressing one frees it and expanding the page later takes another, so a waiter and
// its waker naming frames can name the same word differently and miss each other, and can name
// different words the same way once a freed frame is handed out again.
//
// The owner is a name and is never dereferenced. A waiter whose mapping goes away while it is
// parked is left on a queue nothing will name again and leaves through its timeout, which is also
// what happens to one whose span is replaced under it -- vmarAlloc over a pageset mapping turns
// shared memory into private memory, and the word is then named the other way.
struct FutexKey {
  uintptr_t owner;
  uintptr_t offset;

  bool operator==(const FutexKey &other) const = default;
};

// A thread parked on a word, living in the frame of the call that parked it. Nothing is allocated
// to wait: a thread reaching here has already lost a compare and exchange, and a lock built on
// something that could fail to wait is not a lock.
struct FutexWaiter : public boost::intrusive::slist_base_hook<> {
  FutexKey key;
  Thread *thread;
};

// Queues the current thread on `key`. kSuccess is the only answer that queues it and so the only
// one whose caller goes on to futexPark; kNotReady means the word does not hold `expected` and
// there is nothing to wait for, and kTimedOut means it does but the caller allowed no time to wait
// in. A wait with no time in it must not join the queue even for an instant: a wake counts the
// threads it takes, and one spent on a thread that was only asking is one the thread that needed
// it never gets.
//
// `value` is a kernel mapping of the word; the caller holds whatever keeps the frame behind it in
// place, which AddressSpace::FutexWord is what produces. That may be let go as soon as this
// returns, because nothing afterwards reads the word.
SystemCallError futexEnqueue(FutexWaiter &waiter, const FutexKey &key, const int *value,
                             int expected, int64_t timeout);

// Blocks until a wake or the timeout, taking the waiter back off the queue on the way out. Every
// waiter futexEnqueue queued reaches this, and reaches it with nothing held: it sleeps.
SystemCallError futexPark(FutexWaiter &waiter, int64_t timeout);

// Wakes up to `count` threads parked on `key`.
void futexWake(const FutexKey &key, size_t count);
} // namespace desktop::kernel

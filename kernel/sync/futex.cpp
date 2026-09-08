/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Futexes
 *   Desktop Kernel Core Component
 **********************************************************/
#include "sync_int.h"

#include <kernel/futex.h>
#include <kernel/process.h>
#include <kernel/semaphore.h>

namespace desktop::kernel {
namespace {

// The queues threads park on. A fixed table, statically allocated, because parking must not
// allocate: a thread reaching here has already lost a compare and exchange, and a lock that could
// fail to wait is not one anything can be built on.
//
// A collision costs a walk of the bucket and nothing else, since a waiter that does not match the
// key is stepped over.
struct FutexBucket {
  FutexBucket() noexcept = default;

  Spinlock lock;
  boost::intrusive::slist<FutexWaiter> waiters;
};

constexpr size_t kBuckets = 256;
FutexBucket Buckets[kBuckets];

// Both halves of the key have to reach the bucket number: one owner's words are spread across the
// table, and so are one offset's owners. Their low bits carry no information -- words are four
// bytes apart at their closest and an owner is an aligned pointer -- and they are mixed rather than
// added so that two adjacent locks of one owner do not land together.
FutexBucket &bucketOf(const FutexKey &key) {
  auto hash = ((key.owner >> 4) ^ (key.offset >> 2)) * 0x9e3779b97f4a7c15UL;
  return Buckets[(hash >> 32) % kBuckets];
}
} // namespace

SystemCallError futexEnqueue(FutexWaiter &waiter, const FutexKey &key, const int *value,
                             int expected, int64_t timeout) {
  waiter.key = key;
  waiter.thread = currentThread();

  auto &bucket = bucketOf(key);
  Spinlock::Region lock(bucket.lock);

  // Read under the bucket lock, which is what closes the window this call exists to close: a
  // waker changes the word and then takes this lock, so a value that still matches here is one
  // whose wake has not happened yet and which this is therefore in time to be queued for.
  if (__atomic_load_n(value, __ATOMIC_ACQUIRE) != expected) {
    return SystemCallError::kNotReady;
  }

  // Answered before the queue is joined rather than by parking for no time. A wake takes a stated
  // number of threads off, and one taken by a thread that was only asking whether the word had
  // changed is one the thread that has to be woken never gets.
  if (!timeout) {
    return SystemCallError::kTimedOut;
  }

  bucket.waiters.push_front(waiter);
  return SystemCallError::kSuccess;
}

SystemCallError futexPark(FutexWaiter &waiter, int64_t timeout) {
  // Counting rather than broadcast, and the thread's own rather than the futex's, because a waker
  // signals with the bucket lock already given up: a signal that arrives before this reaches the
  // wait is remembered by the count and the wait comes straight back. That is the same reason
  // Port::send announces outside its own lock.
  bool woken = waiter.thread->futex().wait(timeout);

  auto &bucket = bucketOf(waiter.key);

  {
    Spinlock::Region lock(bucket.lock);

    // Still queued, so nobody took it: this is a timeout, or a thread pulled out of the wait on its
    // way to being terminated.
    if (waiter.is_linked()) {
      bucket.waiters.erase(bucket.waiters.s_iterator_to(waiter));
      return SystemCallError::kTimedOut;
    }
  }

  // Taken off by a waker, so the count is this thread's whether or not the wait above saw it in
  // time. Left unclaimed it would satisfy the next park this thread makes without anyone waking it.
  if (!woken) {
    waiter.thread->futex().wait(0);
  }

  return SystemCallError::kSuccess;
}

void futexWake(const FutexKey &key, size_t count) {
  auto &bucket = bucketOf(key);
  boost::intrusive::slist<FutexWaiter> taken;

  {
    Spinlock::Region lock(bucket.lock);

    for (auto itr = bucket.waiters.begin(); count && (itr != bucket.waiters.end());) {
      if (itr->key != key) {
        ++itr;
        continue;
      }

      auto &waiter = *itr;
      itr = bucket.waiters.erase(itr);
      taken.push_front(waiter);
      --count;
    }
  }

  // Outside the bucket lock, because signalling takes an object lock and reaches the scheduler --
  // neither of which belongs inside a lock every futex in the system contends for.
  while (!taken.empty()) {
    auto &waiter = taken.front();
    taken.pop_front();
    waiter.thread->futex().release();
  }
}
} // namespace desktop::kernel

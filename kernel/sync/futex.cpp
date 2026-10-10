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

// The queues threads park on. A fixed, static table, because parking must not allocate: the thread
// has already lost a compare-and-exchange, and a lock whose wait could fail is useless.
//
// A hash collision only costs walking the bucket, since non-matching waiters are skipped.
struct FutexBucket {
  FutexBucket() noexcept = default;

  Spinlock lock;
  boost::intrusive::slist<FutexWaiter> waiters;
};

constexpr size_t kBuckets = 256;
FutexBucket Buckets[kBuckets];

// Both halves of the key contribute to the bucket, so one owner's words and one offset's owners
// both spread across the table. Their low bits carry no information (words are at least four bytes
// apart and owners are aligned pointers), and they are mixed rather than added so adjacent locks of
// one owner do not collide.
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

  // Read under the bucket lock, which closes the race this call exists for: a waker changes the
  // word and then takes this lock, so a still-matching value means the wake has not happened and
  // this thread will be queued in time.
  if (__atomic_load_n(value, __ATOMIC_ACQUIRE) != expected) {
    return SystemCallError::kNotReady;
  }

  // Answered before joining the queue rather than by parking for zero time. A wake takes a fixed
  // number of threads, and one taken by a thread that was only checking the word is one a real
  // waiter misses.
  if (!timeout) {
    return SystemCallError::kTimedOut;
  }

  bucket.waiters.push_front(waiter);
  return SystemCallError::kSuccess;
}

SystemCallError futexPark(FutexWaiter &waiter, int64_t timeout) {
  // A counting semaphore, per thread rather than per futex, because the waker signals after
  // releasing the bucket lock: a signal arriving before this thread waits is kept in the count and
  // the wait returns immediately. Port::send signals outside its lock for the same reason.
  bool woken = waiter.thread->parking().wait(timeout);

  auto &bucket = bucketOf(waiter.key);

  {
    Spinlock::Region lock(bucket.lock);

    // Still queued, so no waker took it: a timeout, or the thread was pulled out of the wait to be
    // terminated.
    if (waiter.is_linked()) {
      bucket.waiters.erase(bucket.waiters.s_iterator_to(waiter));
      return SystemCallError::kTimedOut;
    }
  }

  // A waker removed it, so its signal belongs to this thread whether or not the wait above saw it.
  // Left unconsumed, it would satisfy this thread's next park without a wake.
  if (!woken) {
    waiter.thread->parking().wait(0);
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

  // Outside the bucket lock, since signalling takes an object lock and calls the scheduler, neither
  // of which belongs inside a lock every futex contends for.
  while (!taken.empty()) {
    auto &waiter = taken.front();
    taken.pop_front();
    waiter.thread->parking().release();
  }
}
} // namespace desktop::kernel

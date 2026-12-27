/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Futexes
 *   Desktop Kernel Core Component
 **********************************************************/
#include "sync_int.h"

#include <kernel/futex.h>
#include <kernel/process.h>
#include <kernel/semaphore.h>
#include <optional>
#include <utility>

namespace desktop::kernel {
namespace {

// The queues threads park on. A fixed, static table, because parking must not allocate: the thread
// has already lost a compare-and-exchange, and a lock whose wait could fail is useless.
//
// A hash collision only costs walking the bucket, since non-matching waiters are skipped.
struct FutexBucket {
  FutexBucket() noexcept = default;

  Spinlock lock{"futex bucket"};
  boost::intrusive::slist<FutexWaiter> waiters;

  // Stamps each waiter as it joins, so a wake taking threads in several batches takes only those
  // that were queued when it began.
  uint64_t joined = 0;

  // How many threads are queued or about to be, read without the lock so a wake with nobody to
  // wake, as most unlocks are, takes none. A waiter counts itself before it reads the word and a
  // waker reads this after changing the word, each across a full barrier, so if the waiter read the
  // old word, the waker sees it counted. See futexWake.
  std::atomic<size_t> waiting{0};
};

// How many threads a wake takes per visit to the bucket lock. It signals them outside the lock, so
// it must hold their semaphores somewhere of its own; a fixed batch keeps that off the heap.
constexpr size_t kWakeBatch = 16;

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

  // Counted before the word is read, so a waker that changes the word after this read sees the
  // count and takes the lock below.
  bucket.waiting.fetch_add(1, std::memory_order_seq_cst);

  // Read under the bucket lock, which closes the race this call exists for: a waker changes the
  // word and then takes this lock, so a still-matching value means the wake has not happened and
  // this thread will be queued in time.
  if (__atomic_load_n(value, __ATOMIC_ACQUIRE) != expected) {
    bucket.waiting.fetch_sub(1, std::memory_order_relaxed);
    return SystemCallError::kNotReady;
  }

  // Answered before joining the queue rather than by parking for zero time. A wake takes a fixed
  // number of threads, and one taken by a thread that was only checking the word is one a real
  // waiter misses.
  if (!timeout) {
    bucket.waiting.fetch_sub(1, std::memory_order_relaxed);
    return SystemCallError::kTimedOut;
  }

  waiter.joined = ++bucket.joined;
  bucket.waiters.push_front(waiter);
  return SystemCallError::kSuccess;
}

SystemCallError futexPark(FutexWaiter &waiter, int64_t timeout, ThreadRef owner) {
  // A counting semaphore, per thread rather than per futex, because the waker signals after
  // releasing the bucket lock: a signal arriving before this thread waits is kept in the count and
  // the wait returns immediately. Port::send signals outside its lock for the same reason.
  bool woken;
  {
    Thread::Donation donation(std::move(owner));
    woken = waiter.thread->parking().wait(timeout);
  }

  auto &bucket = bucketOf(waiter.key);

  {
    Spinlock::Region lock(bucket.lock);

    // Still queued, so no waker took it. Woken anyway means a count left by a late wake from an
    // earlier futex wait (below) or channel call, which is a spurious wake rather than a timeout.
    // Otherwise it is a timeout, or the thread was pulled out of the wait to be terminated.
    if (waiter.is_linked()) {
      bucket.waiters.erase(bucket.waiters.s_iterator_to(waiter));
      bucket.waiting.fetch_sub(1, std::memory_order_relaxed);
      return woken ? SystemCallError::kSuccess : SystemCallError::kTimedOut;
    }
  }

  // A waker removed it, so its signal belongs to this thread whether or not the wait above saw it.
  // Left unconsumed, it would satisfy this thread's next park without a wake. The waker may not
  // have signalled yet, and then this finds nothing and the signal arrives later, satisfying the
  // thread's next futex wait or channel call. Both treat that as a spurious wake.
  if (!woken) {
    waiter.thread->parking().wait(0);
  }

  return SystemCallError::kSuccess;
}

void futexWake(const FutexKey &key, size_t count) {
  auto &bucket = bucketOf(key);

  // Nobody queued on this bucket, so nobody to wake, without taking its lock. The word was changed
  // before this call, and the barrier orders that before reading the count; see `waiting`.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (!bucket.waiting.load(std::memory_order_relaxed)) {
    return;
  }

  std::optional<uint64_t> latest;

  while (count) {
    // The waker's own references, because a waiter it unlinks may leave as soon as the bucket lock
    // is released: one whose wait timed out finds itself unlinked, returns, and takes its frame
    // with it, and its thread may then exit. So nothing below the lock touches a waiter.
    SemaphoreRef taken[kWakeBatch];
    size_t number = 0;

    {
      Spinlock::Region lock(bucket.lock);

      if (!latest) {
        latest = bucket.joined;
      }

      for (auto itr = bucket.waiters.begin();
           count && (number < kWakeBatch) && (itr != bucket.waiters.end());) {
        if ((itr->key != key) || (itr->joined > *latest)) {
          ++itr;
          continue;
        }

        taken[number++] = SemaphoreRef(&itr->thread->parking());
        itr = bucket.waiters.erase(itr);
        bucket.waiting.fetch_sub(1, std::memory_order_relaxed);
        --count;
      }
    }

    // Outside the bucket lock, since signalling takes an object lock and calls the scheduler,
    // neither of which belongs inside a lock every futex contends for.
    for (size_t i = 0; i < number; ++i) {
      taken[i]->release();
    }

    if (number < kWakeBatch) {
      break;
    }
  }
}
} // namespace desktop::kernel

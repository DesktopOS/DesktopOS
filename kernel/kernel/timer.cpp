/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Timer class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/timer.h>

namespace desktop::kernel {

Timer::Timer() : Object(Wait::kSignalled, kSignalReady), maxExpiration_(0), minExpiration_(0) {}

Timer::~Timer() {}

TimerRef Timer::create() { return (new Timer())->makeShared<Timer>(); }

uint64_t Timer::getMaxExpiration() const { return maxExpiration_; }

uint64_t Timer::getMinExpiration() const { return minExpiration_; }

void Timer::set(Type type, uint64_t minExpiration, uint64_t maxExpiration) {
  if (!maxExpiration) {
    maxExpiration = minExpiration;
  }

  if (maxExpiration < minExpiration) {
    throw InvalidParameterException();
  }

  Notifications pending;
  auto requeued = false;
  auto replaced = false;
  auto passed = false;
  uint64_t due = 0;

  {
    // The object lock first, since a waiter registers under it and the expiry signals under it (see
    // expire); the queue lock is the higher level.
    Spinlock::Region object(lock_);

    // Reset to unsignalled; waits from here on block.
    unsignalLocked();

    {
      Spinlock::Region queue(TimerQueueLock);

      // Replaces the previous setting, including an expiry processTimers has taken but not yet
      // signalled: the caller is saying when it next wants to be notified.
      ++generation_;
      expiring_ = false;
      replaced = TimerMinHook::is_linked();
      if (replaced) {
        TimerQueueMin.erase(MinTimerQueue::s_iterator_to(*this));
        TimerQueueMax.erase(MaxTimerQueue::s_iterator_to(*this));
      }

      creationTime_ = getMonotonicTicks();
      type_ = type;

      switch (type) {
      case Type::kAbsolute:
        minExpiration_ = minExpiration;
        maxExpiration_ = maxExpiration;
        break;

      case Type::kRelative:
        // Expiration times are stored as absolute times.
        minExpiration_ = creationTime_ + minExpiration;
        maxExpiration_ = creationTime_ + maxExpiration;
        break;

      default:
        assert(false);
      }

      if (minExpiration_ <= creationTime_) {
        minExpiration_ = 0;
        maxExpiration_ = 0;
        passed = true;
      } else {
        // The queues hold a reference, released when the timer expires. A timer that was already
        // queued keeps the one it has.
        if (!replaced) {
          reference();
        }

        TimerQueueMax.insert(*this);
        TimerQueueMin.insert(*this);
        requeued = true;
        due = maxExpiration_;
      }
    }

    // The expiration has already passed, so signal now.
    if (passed) {
      signalLocked(1, INT_MAX, pending);
    }
  }

  pending.flush();

  // Outside the locks, since this may be the queues' last reference to a timer the caller no longer
  // holds either, and a destructor is arbitrary kernel code.
  if (replaced && !requeued) {
    close();
  }

  // Ensure the CPU timer fires no later than the maximum expiration.
  if (requeued) {
    requestTimer(due);
  }
}

bool Timer::cancel() {
  // Hold a reference, since what follows drops the queues' reference and this must survive to
  // report the result.
  TimerRef self(this);
  bool queued;
  bool armed;

  {
    Spinlock::Region object(lock_);
    Spinlock::Region queue(TimerQueueLock);

    queued = TimerMinHook::is_linked();
    armed = queued || expiring_;
    ++generation_;
    expiring_ = false;

    if (queued) {
      TimerQueueMin.erase(MinTimerQueue::s_iterator_to(*this));
      TimerQueueMax.erase(MaxTimerQueue::s_iterator_to(*this));
      minExpiration_ = 0;
      maxExpiration_ = 0;
    }
  }

  // Outside the lock, since this may be the last reference and a destructor is arbitrary kernel
  // code.
  if (queued) {
    close();
  }

  return armed;
}

uint64_t Timer::takeExpired() {
  TimerQueueMin.erase(MinTimerQueue::s_iterator_to(*this));
  TimerQueueMax.erase(MaxTimerQueue::s_iterator_to(*this));
  minExpiration_ = 0;
  maxExpiration_ = 0;
  expiring_ = true;
  return generation_;
}

void Timer::expire(uint64_t generation) {
  Notifications pending;

  {
    Spinlock::Region object(lock_);

    {
      Spinlock::Region queue(TimerQueueLock);
      if (!expiring_ || (generation != generation_)) {
        return;
      }

      expiring_ = false;
    }

    signalLocked(1, INT_MAX, pending);
  }

  pending.flush();
}
} // namespace desktop::kernel

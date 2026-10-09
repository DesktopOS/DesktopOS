/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

  // Setting an armed timer replaces the previous setting: the caller is saying when it next wants
  // to be notified.
  cancel();

  // Reset to unsignalled; waits from here on block.
  unsignal();

  // Timer state is protected by the timer queue lock.
  {
    Spinlock::Region lock(TimerQueueLock);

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
  }

  // If the expiration has already passed, signal now.
  if (minExpiration_ <= creationTime_) {
    minExpiration_ = 0;
    maxExpiration_ = 0;
    signal();
    return;
  }

  // Insert into the timer queues with a reference, released when the timer expires.
  reference();

  {
    Spinlock::Region lock(TimerQueueLock);
    TimerQueueMax.insert(*this);
    TimerQueueMin.insert(*this);
  }

  // Ensure the CPU timer fires no later than the maximum expiration.
  requestTimer(maxExpiration_);
}

bool Timer::cancel() {
  // Hold a reference, since what follows drops the queues' reference and this must survive to
  // report the result.
  TimerRef self(this);

  {
    Spinlock::Region lock(TimerQueueLock);
    if (!TimerMinHook::is_linked()) {
      return false;
    }

    TimerQueueMin.erase(MinTimerQueue::s_iterator_to(*this));
    TimerQueueMax.erase(MaxTimerQueue::s_iterator_to(*this));
    minExpiration_ = 0;
    maxExpiration_ = 0;
  }

  // Outside the lock, since this may be the last reference and a destructor is arbitrary kernel
  // code.
  close();
  return true;
}
} // namespace desktop::kernel

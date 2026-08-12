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

Timer::Timer() : Object(InternalFlags::kWaitableNotify), maxExpiration_(0), minExpiration_(0) {}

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

  // If an expiration time is non-zero, the timer is active. Active timers cannot be set.
  if ((minExpiration_ != 0) || (maxExpiration_ != 0)) {
    throw InvalidOperationException();
  }

  // Reset timer to unsignalled state. After this point, any thread attempting to wait on this
  // timer will block.
  unsignal();

  // All timer operations are protected by the timer queue lock.
  {
    Lock::Region lock(TimerQueueLock);

    creationTime_ = getMonotonicTicks();
    type_ = type;

    switch (type) {
    case Type::kAbsolute:
      minExpiration_ = minExpiration;
      maxExpiration_ = maxExpiration;
      break;

    case Type::kRelative:
      // Expiration times are always tracked as absolute times.
      minExpiration_ = creationTime_ + minExpiration;
      maxExpiration_ = creationTime_ + maxExpiration;
      break;

    default:
      assert(false);
    }
  }

  // If the timer expiration is before the current time, signal the timer.
  if (minExpiration_ <= creationTime_) {
    minExpiration_ = 0;
    maxExpiration_ = 0;
    signal();
    return;
  }

  // Insert into timer queues and take a reference, which will be closed when the timer is
  // expired.
  reference();

  {
    Lock::Region lock(TimerQueueLock);
    TimerQueueMax.insert(*this);
    TimerQueueMin.insert(*this);
  }

  // Make sure the CPU will fire its timer no later than the maximum expiration time.
  requestTimer(maxExpiration_);
}
} // namespace desktop::kernel

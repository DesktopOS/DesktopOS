/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Timer class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace desktop::kernel {

Timer::Timer(const std::string &path, InternalFlags flags)
    : Object(path, flags), maxExpiration_(0), minExpiration_(0) {
  initializationComplete();
}

Timer::~Timer() {}

TimerRef Timer::Create(const std::string &path, CreateFlags flags) {
  if (isSet(flags, CreateFlags::kCreateOnly | CreateFlags::kOpenOnly) ||
      isSet(flags, CreateFlags::kDirectory)) {
    throw InvalidParameterException();
  }

  InternalFlags internal = InternalFlags::kWaitableNotify;
  if (isSet(flags, CreateFlags::kPersistent)) {
    internal |= InternalFlags::kPersistent;
  }

  if (path.empty()) {
    if (isSet(flags, CreateFlags::kOpenOnly)) {
      throw InvalidParameterException();
    }

    return (new Timer(path, internal))->makeShared<Timer>();
  }

  if (isSet(flags, CreateFlags::kCreateOnly)) {
    return (new Timer(path, internal))->makeShared<Timer>();
  } else if (isSet(flags, CreateFlags::kOpenOnly)) {
    return open<Timer>(path);
  } else {
    try {
      return open<Timer>(path);
    } catch (NotFoundException) {
      return (new Timer(path, internal))->makeShared<Timer>();
    }
  }
}

uint64_t Timer::getMaxExpiration() const { return maxExpiration_; }

uint64_t Timer::getMinExpiration() const { return minExpiration_; }

void Timer::set(Type type, uint64_t minExpiration, uint64_t maxExpiration) {
  if (!maxExpiration) {
    maxExpiration = minExpiration;
  }

  if (maxExpiration < minExpiration) {
    throw InvalidParameterException();
  }

  //
  // If an expiration time is non-zero, the timer is active. Active timers cannot be set.
  //
  if ((minExpiration_ != 0) || (maxExpiration_ != 0)) {
    throw InvalidOperationException();
  }

  //
  // Reset timer to unsignalled state. After this point, any thread attempting to wait on this
  // timer will block.
  //
  unsignal();

  //
  // All timer operations are protected by the timer queue lock.
  //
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
      //
      // Expiration times are always tracked as absolute times.
      //
      minExpiration_ = creationTime_ + minExpiration;
      maxExpiration_ = creationTime_ + maxExpiration;
      break;

    default:
      assert(false);
    }
  }

  //
  // If the timer expiration is before the current time, signal the timer.
  //
  if (minExpiration_ <= creationTime_) {
    minExpiration_ = 0;
    maxExpiration_ = 0;
    signal();
    return;
  }

  //
  // Insert into timer queues and take a reference, which will be closed when the timer is
  // expired.
  //
  reference();

  {
    Lock::Region lock(TimerQueueLock);
    TimerQueueMax.insert(*this);
    TimerQueueMin.insert(*this);
  }

  //
  // Make sure the CPU will fire its timer no later than the maximum expiration time.
  //
  requestTimer(maxExpiration_);
}
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Timers
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/system/timer.h>
#include <stdint.h>

namespace desktop::base {

class TimerRef;

// A timer this holds the last word on.
using Timer = Owned<TimerRef>;

// A waitable object that becomes signalled when its deadline passes, which is what gives a program
// a sleep, a deadline on anything it is waiting for, and a clock that reports on a port -- there
// being no call that waits for time to pass on its own.
class TimerRef : public ObjectRef<TimerTag, TimerRef> {
public:
  using ObjectRef::ObjectRef;

  // Arms it. Deadlines are in microseconds against the monotonic clock, read as `type` says. The
  // slack is how much later than the deadline it may fire, and giving the kernel room is what lets
  // several timers expire in one interrupt.
  //
  // Arming one that is already armed replaces what it was set to and leaves it unsignalled whether
  // or not it had already fired, so a binding made before this is one that hears about this
  // deadline rather than the last.
  void set(SystemCallTimerType type, uint64_t deadline, uint64_t slack = 0) const {
    check(timerSet(handle_, type, deadline, slack));
  }

  // Takes the deadline back, and answers rather than raising when there was none: a timer that
  // already fired is one nothing was left to stop. This does not unsignal it -- whether it fired is
  // what a waiter is waiting to hear.
  bool cancel() const {
    auto error = timerCancel(handle_);
    if (error == SystemCallError::kNotReady) {
      return false;
    }

    check(error);
    return true;
  }

  // A timer carrying every right a timer handle can.
  static Timer create() {
    TimerHandle timer;
    check(timerCreate(&timer));

    return Timer(timer);
  }
};
} // namespace desktop::base

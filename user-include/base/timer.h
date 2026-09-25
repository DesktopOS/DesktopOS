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

// An owned timer.
using Timer = Owned<TimerRef>;

// A waitable object signalled when its deadline passes. Timers provide sleeping, deadlines on
// waits, and periodic notification on a port; no call just waits for time to pass.
class TimerRef : public ObjectRef<TimerTag, TimerRef> {
public:
  using ObjectRef::ObjectRef;

  // Arms the timer. Deadlines are microseconds on the monotonic clock, interpreted according to
  // `type`. `slack` is how late it may fire, which lets several timers expire in one interrupt.
  //
  // Arming replaces any previous setting and unsignals the timer even if it had fired, so a binding
  // made before this hears about this deadline, not the previous one.
  void set(SystemCallTimerType type, uint64_t deadline, uint64_t slack = 0) const {
    check(timerSet(handle_, type, deadline, slack));
  }

  // Cancels the deadline, returning false rather than throwing if there was none (a fired timer has
  // nothing to cancel). Does not unsignal it.
  bool cancel() const {
    auto error = timerCancel(handle_);
    if (error == SystemCallError::kNotReady) {
      return false;
    }

    check(error);
    return true;
  }

  // A timer with every right.
  static Timer create() {
    TimerHandle timer;
    check(timerCreate(&timer));

    return Timer(timer);
  }
};
} // namespace desktop::base

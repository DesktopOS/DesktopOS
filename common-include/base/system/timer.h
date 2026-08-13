/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Timer system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stdint.h>

namespace desktop {

// How a deadline handed to timerSet is read.
enum SystemCallTimerType {
  // Microseconds from now.
  kSystemCallTimerRelative = 0,

  // A monotonic clock reading, of the kind clockGet hands back.
  kSystemCallTimerAbsolute = 1,
};
} // namespace desktop

namespace desktop::base {

// Creates a timer, which is a waitable object that becomes signalled when its deadline passes. The
// handle carries every right a timer handle can; handleDuplicate is how a weaker one is made.
//
// A timer is what gives a program a sleep, a deadline on anything it is waiting for, and a clock
// that reports on a port -- there being no call that waits for time to pass on its own.
SystemCall SystemCallError timerCreate(TimerHandle *timer);

// Arms the timer, which the handle must carry kSet for. Deadlines are in microseconds against the
// monotonic clock, read as `type` says.
//
// The slack is how much later than the deadline it may fire, and zero asks for none. Giving the
// kernel room is what lets several timers expire in one interrupt, so a caller that does not need
// to be woken punctually should say so.
//
// Arming a timer that is already armed replaces what it was set to, and leaves it unsignalled
// whether or not it had already fired. A binding made before the call is therefore one that hears
// about this deadline rather than the last one, which is the order to do the two in.
SystemCall SystemCallError timerSet(TimerHandle timer, long type, uint64_t deadline,
                                    uint64_t slack);

// Disarms the timer, which the handle must carry kSet for. kNotReady when it was not armed, which
// is an answer rather than a failure -- a timer that already fired is one nothing was left to stop.
//
// This does not unsignal it. Whether it fired is what a waiter is waiting to hear, and cancelling
// takes back the deadline rather than the news.
SystemCall SystemCallError timerCancel(TimerHandle timer);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>

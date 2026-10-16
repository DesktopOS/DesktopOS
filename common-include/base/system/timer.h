/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Timer system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <base/system/time.h>
#include <stdint.h>

namespace desktop::base {

// Creates a timer, a waitable object that raises kSignalReady when its deadline passes. The handle
// has every timer right; handleDuplicate makes weaker ones.
//
// Timers provide sleeping, deadlines on waits, and periodic notification on a port; no call just
// waits for time to pass.
SystemCall SystemCallError timerCreate(TimerHandle *timer);

// Arms the timer to fire at `deadline` (see time.h); one already passed fires at once, and
// kDeadlineNever never fires. Requires kSet.
//
// `slack` is how many nanoseconds late the timer may fire; zero asks for none. Slack lets several
// timers expire in one interrupt, so callers that do not need precise wakeups should allow some.
//
// Arming replaces any previous setting and clears kSignalReady even if it had fired, so a binding
// made before arming hears about this deadline, not the previous one. Arm after binding. A
// kWaitEdge binding hears about every deadline it was bound for; a kWaitOnce binding only the
// first.
SystemCall SystemCallError timerSet(TimerHandle timer, uint64_t deadline, uint64_t slack);

// Disarms the timer. Requires kSet. Returns kAlready if it was not armed, which is not a failure:
// a timer that already fired has nothing to cancel.
//
// Does not unsignal it: cancelling withdraws the deadline, not the notification that it passed.
SystemCall SystemCallError timerCancel(TimerHandle timer);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/timer.calls.h>

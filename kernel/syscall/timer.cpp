/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Timer system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <base/system/timer.h>
#include <kernel/timer.h>

// The kernel side of common-include/base/system/timer.h.
namespace desktop::kernel::syscall {

SystemCallError timerCreate(TimerHandle *timer) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // The out parameter before anything is created, for the reason portCreate gives: the handle is
  // the only name for what this makes, so one that could not be reported is one nothing could ever
  // close.
  if (!isWritable(space, timer)) {
    return SystemCallError::kAccess;
  }

  auto created = Timer::create();

  // No unwinding if this throws. The reference here is the only one, so letting go of it destroys
  // the timer on the way out.
  auto value = TimerHandle(caller.handles().add(created, TimerRights::kAll));

  space.copyIn(timer, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError timerSet(TimerHandle timer, long type, uint64_t deadline, uint64_t slack) {
  auto slot = slotOf(timer);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  Timer::Type kind;
  switch (type) {
  case kSystemCallTimerRelative:
    kind = Timer::Type::kRelative;
    break;

  case kSystemCallTimerAbsolute:
    kind = Timer::Type::kAbsolute;
    break;

  default:
    return SystemCallError::kInvalid;
  }

  // The window the timer may fire in, which is what the object below is expressed in terms of. The
  // sum is taken in a width that cannot wrap, so slack large enough to carry the deadline past the
  // end of time is refused rather than arming something in the past.
  if (slack > (UINT64_MAX - deadline)) {
    return SystemCallError::kInvalid;
  }

  TimerRights rights;
  auto target = currentProcess()->handles().lookup<Timer>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, TimerRights::kSet)) {
    return SystemCallError::kAccess;
  }

  target->set(kind, deadline, deadline + slack);
  return SystemCallError::kSuccess;
}

SystemCallError timerCancel(TimerHandle timer) {
  auto slot = slotOf(timer);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  TimerRights rights;
  auto target = currentProcess()->handles().lookup<Timer>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, TimerRights::kSet)) {
    return SystemCallError::kAccess;
  }

  // Nothing to stop is an answer rather than a failure: a timer that has already fired is one
  // whose deadline is gone, and the caller finds that out from the same call either way.
  return target->cancel() ? SystemCallError::kSuccess : SystemCallError::kNotReady;
}
} // namespace desktop::kernel::syscall

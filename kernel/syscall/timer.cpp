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

  // Validate the out parameter before creating anything, as portCreate does: the handle would leak
  // if it could not be reported.
  if (!isWritable(space, timer)) {
    return SystemCallError::kAccess;
  }

  auto created = Timer::create();

  // No unwinding needed if this throws: the local reference is the only one, so dropping it
  // destroys the timer.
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

  // Reject slack that would overflow the deadline rather than arm a timer in the past.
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

  // Nothing to cancel is a result, not a failure: the timer has already fired, and the caller
  // learns that from this call.
  return target->cancel() ? SystemCallError::kSuccess : SystemCallError::kNotReady;
}
} // namespace desktop::kernel::syscall

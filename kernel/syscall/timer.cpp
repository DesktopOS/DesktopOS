/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
    return SystemCallError::kFault;
  }

  auto created = Timer::create();
  if (!chargeCreated(caller, *created, sizeof(Timer))) {
    return SystemCallError::kNoMemory;
  }

  // No unwinding needed if this throws: the local reference is the only one, so dropping it
  // destroys the timer.
  auto value = TimerHandle(caller.handles().add(created, TimerRights::kAll));

  space.copyIn(timer, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError timerSet(TimerHandle timer, uint64_t deadline, uint64_t slack) {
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
    return SystemCallError::kAccessDenied;
  }

  // Slack rounds down, so the timer is never later than it allowed; kDefaultSlack is the same value
  // in microseconds, and asks Timer::set for the calling thread's default. kDeadlineNever arms a
  // timer that never fires.
  auto earliest = microsecondsFor(deadline);
  target->set(Timer::Type::kAbsolute, earliest,
              (slack == kDefaultSlack) ? kDefaultSlack : (slack / 1000));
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
    return SystemCallError::kAccessDenied;
  }

  // Nothing to cancel is a result, not a failure: the timer has already fired, and the caller
  // learns that from this call.
  return target->cancel() ? SystemCallError::kSuccess : SystemCallError::kAlready;
}
} // namespace desktop::kernel::syscall

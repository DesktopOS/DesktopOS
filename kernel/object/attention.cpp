/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Attention object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "object_int.h"
#include <kernel/attention.h>

namespace desktop::kernel {

Attention::Attention() : Object(Wait::kNone, kSignalAttention) {}

AttentionRef Attention::create() { return (new Attention())->makeShared<Attention>(); }

long Attention::defaultExitCode(uint32_t events) {
  if (events & kSignalInterrupt) {
    return kInterruptExitCode;
  }
  if (events & kSignalTerminate) {
    return kTerminateExitCode;
  }
  if (events & kSignalHangUp) {
    return kHangUpExitCode;
  }
  if (events & kSignalAlarm) {
    return kAlarmExitCode;
  }
  return 0;
}

bool Attention::post(uint32_t events, long &exitCode) {
  Notifications pending;
  long code = 0;

  {
    Spinlock::Region lock(lock_);
    if (auto caught = events & caught_) {
      changeSignalsLocked(0, caught, pending);
    }
    code = defaultExitCode(events & ~(caught_ | ignored_));
  }

  pending.flush();
  exitCode = code;
  return code != 0;
}

uint32_t Attention::take(uint32_t events) {
  Notifications pending;
  uint32_t taken = 0;

  {
    Spinlock::Region lock(lock_);
    taken = signalsLocked() & events;
    if (taken) {
      changeSignalsLocked(taken, 0, pending);
    }
  }

  pending.flush();
  return taken;
}

bool Attention::setAction(uint32_t events, AttentionAction action, long &exitCode) {
  Notifications pending;
  long code = 0;

  {
    Spinlock::Region lock(lock_);
    auto waiting = signalsLocked() & events;

    switch (action) {
    case AttentionAction::kCatch:
      caught_ |= events;
      ignored_ &= ~events;
      waiting = 0;
      break;
    case AttentionAction::kIgnore:
      caught_ &= ~events;
      ignored_ |= events;
      break;
    case AttentionAction::kDefault:
      caught_ &= ~events;
      ignored_ &= ~events;
      code = defaultExitCode(waiting);
      break;
    }

    // Only a caught event waits, so whatever no longer is caught is dropped, or has just been
    // decided by its default.
    if (waiting) {
      changeSignalsLocked(waiting, 0, pending);
    }
  }

  pending.flush();
  exitCode = code;
  return code != 0;
}
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Signal dispositions
 *   Desktop Base Library
 **********************************************************/
#include <base/signal.h>
#include <base/spawn.h>

namespace desktop::base {
namespace {

// One entry per signal number the C library defines, in fixed storage rather than a container,
// since it is written from sigaction() and read after an interrupted read, neither of which should
// allocate.
constexpr int kSignals = 128;

struct sigaction Actions[kSignals];
bool Recorded[kSignals];

bool numbered(int signal) { return (signal > 0) && (signal < kSignals); }
} // namespace

bool setSignalAction(int signal, const struct sigaction *action, struct sigaction *previous) {
  if (!numbered(signal)) {
    return false;
  }

  // Read before writing, so a caller passing the same action for both (the usual way to install a
  // handler and save the old one) gets the previous value.
  if (previous) {
    if (Recorded[signal]) {
      *previous = Actions[signal];
    } else {
      *previous = {};
      previous->sa_handler = SIG_DFL;
    }
  }

  if (action) {
    Actions[signal] = *action;
    Recorded[signal] = true;

    // A handler for a fault needs the dispatcher that runs it; see faults.cpp.
    auto handler = (action->sa_flags & SA_SIGINFO) ? reinterpret_cast<void *>(action->sa_sigaction)
                                                   : reinterpret_cast<void *>(action->sa_handler);
    if (synchronousSignal(signal) && handler && (handler != reinterpret_cast<void *>(SIG_DFL)) &&
        (handler != reinterpret_cast<void *>(SIG_IGN))) {
      startSignalDispatcher();
    }

    // A process ignoring SIGCHLD, or asking with SA_NOCLDWAIT, leaves no child to collect.
    if (signal == SIGCHLD) {
      setEndedChildrenReleased((handler == reinterpret_cast<void *>(SIG_IGN)) ||
                               (action->sa_flags & SA_NOCLDWAIT));
    }

    // The attention signals' actions are the kernel's to take; see attention.cpp.
    noteAttentionAction(signal, *action);
  }

  return true;
}

bool deliverSignal(int signal) {
  if (!numbered(signal) || !Recorded[signal]) {
    return false;
  }

  // A copy, since the handler may install another.
  const auto action = Actions[signal];

  // SIG_DFL is a null handler and there is no default action to take; SIG_IGN ignores it
  // explicitly.
  if ((action.sa_flags & SA_SIGINFO) ? !action.sa_sigaction
                                     : (!action.sa_handler || (action.sa_handler == SIG_IGN))) {
    return false;
  }

  // Held as a kernel holds them for a handler: sa_mask, and the signal itself unless SA_NODEFER.
  // The caller's mask comes back when the handler returns, whatever the handler made it, and what
  // that releases is delivered then.
  sigset_t during = action.sa_mask;
  if (!(action.sa_flags & SA_NODEFER)) {
    sigaddset(&during, signal);
  }
  sigset_t saved{};
  (void)holdSignals(SIG_BLOCK, &during, &saved);

  if (action.sa_flags & SA_SIGINFO) {
    // Only the signal number: a signal raised here has no sender, faulting address or status.
    siginfo_t information = {};
    information.si_signo = signal;
    action.sa_sigaction(signal, &information, nullptr);
  } else {
    action.sa_handler(signal);
  }

  (void)holdSignals(SIG_SETMASK, &saved, nullptr);
  return true;
}
} // namespace desktop::base

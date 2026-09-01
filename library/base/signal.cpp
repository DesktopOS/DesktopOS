/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Signal dispositions
 *   Desktop Base Library
 **********************************************************/
#include <base/signal.h>

namespace desktop::base {
namespace {

// One entry per signal the C library numbers, in fixed storage. A table rather than a container:
// this is written from sigaction() and read from a read that was interrupted, and neither is a
// place to allocate.
constexpr int kSignals = 128;

struct sigaction Actions[kSignals];
bool Recorded[kSignals];

bool numbered(int signal) { return (signal > 0) && (signal < kSignals); }
} // namespace

bool setSignalAction(int signal, const struct sigaction *action, struct sigaction *previous) {
  if (!numbered(signal)) {
    return false;
  }

  // Read before written, so that a caller passing the same signal both ways -- which is how a
  // program installs a handler and remembers what to put back -- gets what was there.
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
  }

  return true;
}

bool deliverSignal(int signal) {
  if (!numbered(signal) || !Recorded[signal]) {
    return false;
  }

  const auto &action = Actions[signal];

  if (action.sa_flags & SA_SIGINFO) {
    if (!action.sa_sigaction) {
      return false;
    }

    // Enough of one to say which signal it is. There is no sender, no faulting address and no
    // status to report, because nothing here raises a signal that would have any of them.
    siginfo_t information = {};
    information.si_signo = signal;
    action.sa_sigaction(signal, &information, nullptr);
    return true;
  }

  // SIG_DFL is a null handler and there is no default action to take; SIG_IGN is the program
  // saying so itself.
  if (!action.sa_handler || (action.sa_handler == SIG_IGN)) {
    return false;
  }

  action.sa_handler(signal);
  return true;
}
} // namespace desktop::base

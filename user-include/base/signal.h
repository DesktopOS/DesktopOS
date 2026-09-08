/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Signal dispositions
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <desktop/export.h>
#include <signal.h>

// Signal-handler registrations used by terminal reads and by raise(). SIGINT and
// SIGWINCH handlers run synchronously on the reading thread, outside the executor and
// outside the descriptor table's lock, before read returns EINTR. raise() and a kill()
// naming the calling process reach the same table; a signal with no handler takes its
// default action, which for everything but SIGCHLD, SIGCONT, SIGURG and SIGWINCH ends
// the program with status 128 plus the signal. There is no delivery to another process,
// no asynchronous delivery, no signal mask, and no pending-signal queue.
namespace desktop::base {

// Records what sigaction() was told and reports what it had been told before. Either pointer may be
// null, as sigaction's own may. False for a signal number outside the range this keeps, which is
// the EINVAL sigaction owes for one.
Export bool setSignalAction(int signal, const struct sigaction *action, struct sigaction *previous);

// Runs what the program installed for `signal`. False when it installed nothing, asked for the
// default, or asked for the signal to be ignored -- in each of which cases there is nothing to run
// and the caller carries on.
Export bool deliverSignal(int signal);
} // namespace desktop::base

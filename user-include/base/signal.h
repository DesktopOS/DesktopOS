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

// Signal-handler registrations used by terminal reads. SIGINT and SIGWINCH handlers
// run synchronously on the reading thread, outside the executor, before read returns
// EINTR. There is no asynchronous delivery, signal mask, or pending-signal queue.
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

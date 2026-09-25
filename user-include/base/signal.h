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

// Records the action sigaction() set and returns the previous one. Either pointer may be null, as
// with sigaction. False for a signal number out of range (sigaction's EINVAL).
Export bool setSignalAction(int signal, const struct sigaction *action, struct sigaction *previous);

// Runs the program's handler for `signal`. False if there is none, it is the default, or it is
// ignored, in which case the caller continues.
Export bool deliverSignal(int signal);
} // namespace desktop::base

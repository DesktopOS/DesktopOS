/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Signal dispositions
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <desktop/export.h>
#include <signal.h>

// Signal-handler registrations used by terminal reads, by raise(), and for exceptions.
// SIGINT and SIGWINCH handlers run synchronously on the reading thread, outside the
// executor and outside the descriptor table's lock, before read returns EINTR. raise()
// and a kill() naming the calling process reach the same table; a signal with no handler
// takes its default action, which for everything but SIGCHLD, SIGCONT, SIGURG and
// SIGWINCH ends the program with status 128 plus the signal, raised first as a software
// exception so a crash handler sees it. SIGSEGV, SIGBUS, SIGILL, SIGFPE and SIGTRAP
// handlers run on the faulting thread for the exceptions that stand for them; see
// library/base/faults.cpp and kernel/exceptions.md. There is no delivery to another
// process, no asynchronous delivery, no signal mask, and no pending-signal queue.
namespace desktop::base {

// Records the action sigaction() set and returns the previous one. Either pointer may be null, as
// with sigaction. False for a signal number out of range (sigaction's EINVAL).
Export bool setSignalAction(int signal, const struct sigaction *action, struct sigaction *previous);

// Runs the program's handler for `signal`. False if there is none, it is the default, or it is
// ignored, in which case the caller continues.
Export bool deliverSignal(int signal);

// Whether `signal` is one an exception stands for: SIGSEGV, SIGBUS, SIGILL, SIGFPE or SIGTRAP.
bool synchronousSignal(int signal);

// Starts the thread that turns exceptions into calls to those signals' handlers, once. Called
// when one of them is first given a handler.
void startSignalDispatcher();

// sigaltstack: the calling thread's alternate stack for handlers that ask for it. Returns zero or
// an errno value.
int setAlternateStack(const stack_t *stack, stack_t *previous);
} // namespace desktop::base

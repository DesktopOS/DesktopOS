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

// Where sigaction() puts what it was told.
//
// This is not a signal implementation and is not the beginning of one. The kernel raises nothing:
// there is no mask, no queue, no interruption of a running thread and no default action. What is
// here is the record -- so that a terminal read which answers with an event can call what the
// program said it wanted.
//
// Those events are a terminal changing size and its interrupt key. The descriptor table in
// library/base-cpp calls deliverSignal(SIGWINCH) or deliverSignal(SIGINT) before returning EINTR,
// which is exactly the shape a program is written for: read fails, its handler runs, and it reads
// again. Nothing else reaches here, and a handler a program installs for anything else is accepted
// and never runs.
//
// A handler runs on the stack of whoever called deliverSignal, synchronously, outside any executor
// -- because it is the program's own code and may ask the C library questions of its own.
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

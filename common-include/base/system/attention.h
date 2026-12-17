/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Attention system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/process.h>
#include <base/system/systemcall.h>
#include <stdint.h>

// Every process has one attention object: where other programs ask it for attention without
// interrupting what its threads are doing. An event posted to it is one of the kSignalAttention
// bits in object.h, an interrupt, a request to terminate, a hang-up, a window change, an alarm or
// a child that ended, and what happens next is the action the process chose for that event:
//
// - kDefault: an interrupt, a request to terminate, a hang-up or an alarm ends the process at once,
//   with the exit code a shell reports for the signal it stands for; a window change or a child
//   that ended is dropped.
// - kIgnore: the event is dropped.
// - kCatch: the event's bit is set on the object until the process takes it. Posting it again
//   before then changes nothing, so an event is a condition to look at rather than a count.
//
// Nothing interrupts a thread. The process watches the object through a port like any other
// source, and the C library runs sigaction handlers for caught events at its blocking calls, and
// on a thread of its own for a program that asks. See kernel/attention.md.

// In desktop rather than desktop::base, like Handle: both sides of a call use these.
namespace desktop {

enum class AttentionAction : uint32_t {
  kDefault = 0,
  kIgnore = 1,
  kCatch = 2,
};

// The exit codes the default action ends a process with: the signal each event stands for, as one
// a signal ended (signalledExitCode in process.h).
inline constexpr long kInterruptExitCode = signalledExitCode(2);
inline constexpr long kHangUpExitCode = signalledExitCode(1);
inline constexpr long kTerminateExitCode = signalledExitCode(15);
inline constexpr long kAlarmExitCode = signalledExitCode(14);
} // namespace desktop

namespace desktop::base {

// A new handle to the calling process's attention object, with every attention right, for
// watching it through a port (objectWaitAsync in object.h). Its signals are the caught events not
// yet taken.
SystemCall SystemCallError attentionOpen(AttentionHandle *attention);

// Posts `events` to a process's attention object. Requires ProcessRights::kAttention, which
// kCurrentProcess carries. kInvalid unless `events` is a nonzero set of kSignalAttention bits.
//
// Each event takes the target's action for it. If one ends the process, a caller posting to itself
// does not return; posting to a process that is already ending does nothing.
SystemCall SystemCallError attentionPost(ProcessHandle process, uint32_t events);

// Clears whichever of `events` are set on the calling process's attention object and reports them
// in `taken`, zero if none are. One thread takes each posting, however many look at once.
SystemCall SystemCallError attentionTake(uint32_t events, uint32_t *taken);

// Sets the calling process's action for each of `events`. Ignoring an event drops it if it is
// waiting to be taken. Returning one to kDefault takes the default action for it if it is waiting,
// so an interrupt caught but not yet taken ends the process then, as POSIX has a pending signal
// whose handler is reset.
SystemCall SystemCallError attentionSetAction(uint32_t events, AttentionAction action);

// Asks for kSignalChild to be posted to the calling process's attention object when `process`
// ends, once its exit code can be read. Requires ProcessRights::kObserve, as waiting for it does.
// A process reports to one attention object, so a later call, from any process, replaces an
// earlier one; a process whose exit code can already be read reports at once. kInvalid for the
// calling process itself.
//
// This is SIGCHLD: a program's children are created by the Loader, so the kernel's parent is not
// who launched them, and the launcher names each child here instead.
SystemCall SystemCallError attentionReportExit(ProcessHandle process);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/attention.calls.h>

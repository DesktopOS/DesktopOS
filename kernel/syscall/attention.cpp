/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Attention system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <base/system/attention.h>
#include <kernel/attention.h>

// The kernel side of common-include/base/system/attention.h.
namespace desktop::kernel::syscall {
namespace {

// Events are attention bits and nothing else; an empty set names nothing to do.
bool validEvents(uint32_t events) { return events && !(events & ~kSignalAttention); }
} // namespace

SystemCallError attentionOpen(AttentionHandle *attention) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, attention)) {
    return SystemCallError::kFault;
  }

  // Every program the kernel or a loader creates has one; only the system process has none, and it
  // makes no system calls.
  const auto &object = caller.attention();
  if (!object) {
    return SystemCallError::kInvalid;
  }

  auto value = AttentionHandle(caller.handles().add(object, AttentionRights::kAll));
  space.copyIn(attention, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError attentionPost(ProcessHandle process, uint32_t events) {
  if (!validEvents(events)) {
    return SystemCallError::kInvalid;
  }

  ProcessRights rights;
  auto target = resolve(*currentProcess(), process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, ProcessRights::kAttention)) {
    return SystemCallError::kAccessDenied;
  }

  // Ends the target if its action says so, and does not return if that is the caller.
  target->postAttention(events);
  return SystemCallError::kSuccess;
}

SystemCallError attentionTake(uint32_t events, uint32_t *taken) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, taken)) {
    return SystemCallError::kFault;
  }

  if (!validEvents(events) || !caller.attention()) {
    return SystemCallError::kInvalid;
  }

  auto result = caller.attention()->take(events);
  space.copyIn(taken, &result, sizeof(result));
  return SystemCallError::kSuccess;
}

SystemCallError attentionSetAction(uint32_t events, AttentionAction action) {
  if (!validEvents(events)) {
    return SystemCallError::kInvalid;
  }

  switch (action) {
  case AttentionAction::kDefault:
  case AttentionAction::kIgnore:
  case AttentionAction::kCatch:
    break;
  default:
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  if (!caller.attention()) {
    return SystemCallError::kInvalid;
  }

  long code = 0;
  if (caller.attention()->setAction(events, action, code)) {
    caller.exit(code);
    terminateCurrentThread();
  }
  return SystemCallError::kSuccess;
}

SystemCallError attentionReportExit(ProcessHandle process) {
  auto &caller = *currentProcess();
  if (!caller.attention()) {
    return SystemCallError::kInvalid;
  }

  ProcessRights rights;
  auto target = resolve(caller, process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, ProcessRights::kObserve)) {
    return SystemCallError::kAccessDenied;
  }

  // A process reporting its own end to itself would hold its own attention object past teardown
  // for nothing: no thread is left to take the event.
  if (target.get() == &caller) {
    return SystemCallError::kInvalid;
  }

  target->reportExitTo(caller.attention());
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

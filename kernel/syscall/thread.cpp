/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/processor.h>

// The kernel side of common-include/base/system/thread.h.
namespace desktop::kernel::syscall {

SystemCallError threadYield() {
  Thread::yield();
  return SystemCallError::kSuccess;
}

SystemCallError threadSetLatency(ThreadLatency latency) {
  Thread::Latency chosen;
  switch (latency) {
  case ThreadLatency::kInteractive:
    chosen = Thread::Latency::kInteractive;
    break;
  case ThreadLatency::kNormal:
    chosen = Thread::Latency::kNormal;
    break;
  case ThreadLatency::kBackground:
    chosen = Thread::Latency::kBackground;
    break;
  default:
    return SystemCallError::kInvalid;
  }

  Thread::current()->setLatency(chosen);

  // The scheduler applies the class at each switch; this thread is running now.
  performanceSwitch(false, chosen == Thread::Latency::kInteractive, getMonotonicTicks());
  return SystemCallError::kSuccess;
}

SystemCallError threadGetLatency(ThreadLatency *latency) {
  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, latency)) {
    return SystemCallError::kFault;
  }

  ThreadLatency value;
  switch (Thread::current()->getLatency()) {
  case Thread::Latency::kInteractive:
    value = ThreadLatency::kInteractive;
    break;
  case Thread::Latency::kNormal:
    value = ThreadLatency::kNormal;
    break;
  case Thread::Latency::kBackground:
    value = ThreadLatency::kBackground;
    break;
  }

  space.copyIn(latency, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError threadSetPriority(ThreadHandle value, ThreadPriority priority) {
  Thread::Priority relative;
  switch (priority) {
  case ThreadPriority::kNormal:
    relative = Thread::Priority::kNormal;
    break;
  case ThreadPriority::kLow:
    relative = Thread::Priority::kLow;
    break;
  case ThreadPriority::kIdle:
    relative = Thread::Priority::kIdle;
    break;
  default:
    return SystemCallError::kInvalid;
  }

  ThreadRights rights;
  auto thread = resolve(*currentProcess(), value, rights);
  if (!thread) {
    return SystemCallError::kBadFile;
  }

  // No authority beyond the handle: none of these values places a thread above its process, whose
  // level is what authority granted. kCurrentThread carries every right, so a thread can always set
  // its own.
  if (!hasRights(rights, ThreadRights::kSetPriority)) {
    return SystemCallError::kAccessDenied;
  }

  thread->setPriority(relative);
  return SystemCallError::kSuccess;
}

SystemCallError threadSetName(ThreadHandle value, const char *name, size_t nameLength) {
  if (nameLength >= desktop::kThreadNameSize) {
    return SystemCallError::kInvalid;
  }

  // Copied before resolving the handle, as vmarLabel does: reading user memory can fault, and
  // nothing is changed if it does.
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();
  char local[desktop::kThreadNameSize];
  if (nameLength && !space.copyOut(local, name, nameLength)) {
    return SystemCallError::kFault;
  }

  ThreadRights rights;
  auto thread = resolve(caller, value, rights);
  if (!thread) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, ThreadRights::kSetName)) {
    return SystemCallError::kAccessDenied;
  }

  thread->setName(local, nameLength);
  return SystemCallError::kSuccess;
}

void threadExit() {
  // Ends this thread only. If it is the process's last thread, the reaper still tears the process
  // down, with exit code zero.
  terminateCurrentThread();
}

SystemCallError threadSetPointer(void *address) {
  // A zero-length range is still checked, so a thread pointer at the very top of user space is
  // refused rather than faulting on first use.
  if (!isUserRange(address, 1)) {
    return SystemCallError::kFault;
  }

  Thread::current()->setThreadPointer(address);
  return SystemCallError::kSuccess;
}

SystemCallError threadCreate(ProcessHandle process, void *entryPoint, void *stackTop,
                             void *argument, ThreadHandle *handle) {
  // The argument is opaque and not checked: it is placed in a register, and its meaning is up to
  // the caller and the thread.
  (void)argument;

  auto &creator = *currentProcess();
  auto &space = creator.addressSpace();
  if (!isWritable(space, handle)) {
    return SystemCallError::kFault;
  }

  // kCurrentProcess for a program creating a thread in itself, which is how the C library calls
  // this.
  ProcessRights rights;
  auto target = resolve(creator, process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // Without this right, a process handle only names the process. It is the handle's strongest
  // right: a thread in a process can reach everything the process has, so creating one is
  // equivalent to acting as the process.
  if (!hasRights(rights, ProcessRights::kControl)) {
    return SystemCallError::kAccessDenied;
  }

  // Thread::create rejects an entry point or stack outside user space, and the system process, with
  // InvalidParameterException, which the dispatcher reports as kInvalid.
  auto thread = Thread::create(target, entryPoint, stackTop, argument);

  // Charged to the process it runs in, which is not the caller's when a loader starts another
  // process. That process has exited if it has no account; the thread will not run either way.
  if (!thread->kernelCharge().take(target->account().get(),
                                   sizeof(Thread) + Thread::kernelStackBytes())) {
    return SystemCallError::kNoMemory;
  }
  auto value = ThreadHandle(creator.handles().add(thread, ThreadRights::kAll));
  space.copyIn(handle, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError threadStart(ThreadHandle value) {
  ThreadRights rights;
  auto thread = resolve(*currentProcess(), value, rights);
  if (!thread) {
    return SystemCallError::kBadFile;
  }

  // A separate right, so a caller can prepare a thread and hand out a handle that names it but
  // cannot start it.
  if (!hasRights(rights, ThreadRights::kStart)) {
    return SystemCallError::kAccessDenied;
  }

  // Starting a thread that is not suspended throws InvalidOperationException, reported as kInvalid.
  thread->start();
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/processor.h>

// The kernel side of common-include/base/system/thread.h.
namespace desktop::kernel::syscall {

SystemCallError threadYield() {
  sleep(1);
  return SystemCallError::kSuccess;
}

SystemCallError threadSetLatency(long latency) {
  Thread::Latency chosen;
  switch (latency) {
  case base::kThreadLatencyInteractive:
    chosen = Thread::Latency::kInteractive;
    break;
  case base::kThreadLatencyNormal:
    chosen = Thread::Latency::kNormal;
    break;
  case base::kThreadLatencyBackground:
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

void exitThread(long) {
  // Ends this thread only. If it is the process's last thread, the reaper still tears the process
  // down, but with exit code zero: there is no way to read a thread's code. Programs that want
  // their exit code reported use processExit, as the C library's exit does.
  terminateCurrentThread();
}

SystemCallError setThreadPointer(void *address) {
  // A zero-length range is still checked, so a thread pointer at the very top of user space is
  // refused rather than faulting on first use.
  if (!isUserRange(address, 1)) {
    return SystemCallError::kAccess;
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
    return SystemCallError::kAccess;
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
  if (!hasRights(rights, ProcessRights::kCreateThread)) {
    return SystemCallError::kAccess;
  }

  // Thread::create rejects an entry point or stack outside user space, and the system process, with
  // InvalidParameterException, which the dispatcher reports as kInvalid.
  auto thread = Thread::create(target, entryPoint, stackTop, argument);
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
    return SystemCallError::kAccess;
  }

  // Starting a thread that is not suspended throws InvalidOperationException, reported as kInvalid.
  thread->start();
  return SystemCallError::kSuccess;
}

SystemCallError threadGetId(ThreadHandle value, uint64_t *id) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, id)) {
    return SystemCallError::kAccess;
  }

  // Resolve either the calling thread or a real thread handle, including a suspended thread whose
  // creator needs its ID before starting it.
  ThreadRights rights;
  auto thread = resolve(caller, value, rights);
  if (!thread) {
    return SystemCallError::kBadFile;
  }

  // Widened here: return values are register-width, and the kernel's counter is narrower.
  uint64_t identifier = thread->getId();
  space.copyIn(id, &identifier, sizeof(identifier));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

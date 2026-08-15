/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

// The kernel side of common-include/base/system/thread.h.
namespace desktop::kernel::syscall {

void exitThread(long code) {
  DbgPrintf("Thread %u of process %u (%s) exited with code %ld", currentThread()->getId(),
            currentProcess()->getId(), currentProcess()->getImageName().c_str(), code);

  // This thread only. A process whose last thread leaves this way is torn down by the reaper all
  // the same, but with an exit code of zero: the code above belongs to the thread, and there is
  // nowhere to read a thread's back from. A program that wants its own code reported exits through
  // processExit, which is where the C library's exit goes.
  terminateCurrentThread();
}

SystemCallError setThreadPointer(void *address) {
  // A zero length range is still checked, so that a thread pointer at the very top of user space is
  // refused rather than accepted and then faulting on the first access through it.
  if (!isUserRange(address, 1)) {
    return SystemCallError::kAccess;
  }

  Thread::current()->setThreadPointer(address);
  return SystemCallError::kSuccess;
}

SystemCallError threadCreate(ProcessHandle process, void *entryPoint, void *stackTop,
                             void *argument, ThreadHandle *handle) {
  // The argument is opaque and is not checked at all: it lands in a register, and what it means is
  // between the caller and the thread it is creating.
  (void)argument;

  auto &creator = *currentProcess();
  auto root = creator.getPageDirectory();
  if (!isWritable(creator.addressSpace(), handle)) {
    return SystemCallError::kAccess;
  }

  // kCurrentProcess is what a program putting a thread in itself passes, and is what the C
  // library's thread creation reaches this with.
  ProcessRights rights;
  auto target = resolve(creator, process, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // A process handle without this is a name for a process rather than a way into it. It is the
  // strongest thing this handle permits: a thread of a process reaches everything that process has,
  // so whoever may put one there may do whatever the process may do.
  if (!hasRights(rights, ProcessRights::kCreateThread)) {
    return SystemCallError::kAccess;
  }

  // Thread::create refuses an entry point or stack outside user space, along with the system
  // process, and throws InvalidParameterException -- which the dispatcher reports as kInvalid.
  auto thread = Thread::create(target, entryPoint, stackTop, argument);
  auto value = ThreadHandle(creator.handles().add(thread, ThreadRights::kAll));
  copyToUserAddressSpace(root, handle, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError threadStart(ThreadHandle value) {
  ThreadRights rights;
  auto thread = resolve(*currentProcess(), value, rights);
  if (!thread) {
    return SystemCallError::kBadFile;
  }

  // Separating the handle that names a thread from the one that may run it is what lets a caller
  // prepare a thread and hand out a name for it that cannot start it.
  if (!hasRights(rights, ThreadRights::kStart)) {
    return SystemCallError::kAccess;
  }

  // A thread that is not suspended is InvalidOperationException, which the dispatcher reports as
  // kInvalid.
  thread->start();
  return SystemCallError::kSuccess;
}

SystemCallError threadGetId(ThreadHandle value, uint64_t *id) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, id)) {
    return SystemCallError::kAccess;
  }

  // kCurrentThread is the whole of what the C library asks this, filling in a control block for a
  // thread that does not have one yet.
  ThreadRights rights;
  auto thread = resolve(caller, value, rights);
  if (!thread) {
    return SystemCallError::kBadFile;
  }

  // Widened here rather than in the interface: the identifier is register width across the call
  // like every other value that comes back, and the kernel's own counter is narrower than that.
  uint64_t identifier = thread->getId();
  space.copyIn(id, &identifier, sizeof(identifier));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

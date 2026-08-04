/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <private/kernel.h>
#include <private/process.h>

// The kernel side of common-include/base/system/thread.h.
namespace desktop::kernel::syscall {

void exitThread(long code) {
  DbgPrintf("Process %u (%s) exited with code %ld", currentPcb()->currentProcess->getId(),
            currentPcb()->currentProcess->getImageName().c_str(), code);

  terminateCurrentThread();

  // terminateCurrentThread only asks the scheduler to run, and returns. Returning from here would
  // put the process back in ring three to keep executing until the scheduler interrupt arrived, so
  // wait here instead. This thread is terminated and is never selected again, so the halt is not
  // resumed.
  for (;;) {
    asm volatile("hlt");
  }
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
  auto slot = slotOf(process);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  // The argument is opaque and is not checked at all: it lands in a register, and what it means is
  // between the caller and the thread it is creating.
  (void)argument;

  auto &creator = *currentPcb()->currentProcess;
  auto root = creator.getPageDirectory();
  if (!isWritable(creator.addressSpace(), handle)) {
    return SystemCallError::kAccess;
  }

  auto target = creator.handles().lookup<Process>(slot);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  // Thread::create refuses an entry point or stack outside user space, along with the system
  // process, and throws InvalidParameterException -- which the dispatcher reports as kInvalid.
  auto thread = Thread::create(target, entryPoint, stackTop, argument);
  auto value = ThreadHandle(creator.handles().add(thread));
  copyToUserAddressSpace(root, handle, &value, sizeof(value));
  return SystemCallError::kSuccess;
}

SystemCallError threadStart(ThreadHandle value) {
  auto slot = slotOf(value);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  auto thread = currentPcb()->currentProcess->handles().lookup<Thread>(slot);
  if (!thread) {
    return SystemCallError::kBadFile;
  }

  // A thread that is not suspended is InvalidOperationException, which the dispatcher reports as
  // kInvalid.
  thread->start();
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

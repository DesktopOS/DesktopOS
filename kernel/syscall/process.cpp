/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <private/kernel.h>
#include <private/process.h>

// The kernel side of common-include/base/system/process.h.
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
} // namespace desktop::kernel::syscall

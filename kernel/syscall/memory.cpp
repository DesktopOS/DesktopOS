/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <private/kernel.h>
#include <private/process.h>

// The kernel side of common-include/base/system/memory.h.
namespace desktop::kernel::syscall {

long allocateMemory(void *hint, size_t length) {
  // The hint is accepted and ignored. Honouring it would mean a virtual address allocator that can
  // place a mapping rather than only append one, which is the same work as making free reusable.
  (void)hint;

  if (!length) {
    return -kSystemCallErrorInvalid;
  }

  auto address = currentPcb()->currentProcess->mapAnonymous(length);
  if (!address) {
    return -kSystemCallErrorNoMemory;
  }

  return static_cast<long>(reinterpret_cast<uintptr_t>(address));
}

long freeMemory(void *address, size_t length) {
  if (!isUserRange(address, length)) {
    return -kSystemCallErrorAccess;
  }

  currentPcb()->currentProcess->unmapAnonymous(address, length);
  return 0;
}
} // namespace desktop::kernel::syscall

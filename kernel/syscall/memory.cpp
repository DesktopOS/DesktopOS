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

SystemCallError allocateMemory(void *hint, size_t length, void **address) {
  // The hint is accepted and ignored. Honouring it would mean a virtual address allocator that can
  // place a mapping rather than only append one, which is the same work as making free reusable.
  (void)hint;

  if (!length) {
    return SystemCallError::kInvalid;
  }

  if (!isUserRange(address, sizeof(*address))) {
    return SystemCallError::kAccess;
  }

  auto root = currentPcb()->currentProcess->getPageDirectory();

  // Checked before the mapping is made rather than after. A mapping this could not report would
  // have to be unmapped again, and the range to unmap is the thing that was not reportable.
  if (!userPhysicalAddress(root, address)) {
    return SystemCallError::kAccess;
  }

  auto mapping = currentPcb()->currentProcess->mapAnonymous(length);
  if (!mapping) {
    return SystemCallError::kNoMemory;
  }

  copyToUserAddressSpace(root, address, &mapping, sizeof(mapping));
  return SystemCallError::kSuccess;
}

SystemCallError freeMemory(void *address, size_t length) {
  if (!isUserRange(address, length)) {
    return SystemCallError::kAccess;
  }

  currentPcb()->currentProcess->unmapAnonymous(address, length);
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

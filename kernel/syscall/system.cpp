/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System information system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

// The kernel side of common-include/base/system/system.h.
namespace desktop::kernel::syscall {

SystemCallError systemMemoryInfo(desktop::SystemMemoryInfo *info) {
  auto &space = currentProcess()->addressSpace();
  if (!isWritable(space, info)) {
    return SystemCallError::kAccess;
  }

  // Built here and copied out in one piece, so that the numbers a caller reads were all true at the
  // same instant. Read one at a time through the pointer they would not be.
  desktop::SystemMemoryInfo answer = {
      .totalPages = totalPageCount(),
      .freePages = freePageCount(),
      .pageSize = kPageSize,
      .kernelPages = kernelPageCount(),
      .cachedPages = cachedPageCount(),
      .pressure = memoryPressure(),
      .faultReclaims = faultReclaimCount(),
  };

  copyToUserAddressSpace(space.root(), info, &answer, sizeof(answer));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

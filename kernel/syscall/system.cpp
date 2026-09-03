/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System information system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"

#include <kernel/pressure.h>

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

SystemCallError systemPressureObject(desktop::PressureHandle *pressure) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Proved writable before the handle is made, because the handle is the only name for what it
  // names and one that could not be reported would be one nothing could ever close.
  if (!isWritable(space, pressure)) {
    return SystemCallError::kAccess;
  }

  auto handle = caller.handles().add(Pressure::instance(), PressureRights::kAll);
  space.copyIn(pressure, &handle, sizeof(handle));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

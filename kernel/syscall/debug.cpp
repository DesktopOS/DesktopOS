/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Debug port system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <kernel/console.h>
#include <kernel/debug.h>

// The kernel side of common-include/base/system/debug.h.
namespace desktop::kernel::syscall {

// Larger writes are done in several passes. The buffer is on the kernel stack, which is four pages,
// most needed by the exception unwinder.
constexpr size_t kMaxWriteLength = 256;

SystemCallError debugWrite(const void *buffer, size_t length, size_t *written) {
  if (!isUserRange(buffer, length)) {
    return SystemCallError::kAccess;
  }

  auto &space = currentProcess()->addressSpace();

  if (!isWritable(space, written)) {
    return SystemCallError::kAccess;
  }

  size_t count = 0;

  while (count < length) {
    char local[kMaxWriteLength];
    auto chunk = std::min(length - count, sizeof(local));

    // Validate one chunk at a time rather than the whole buffer: the length is the caller's, and
    // validating a terabyte (faulting in every page of a reservation) would itself cause the damage
    // the check prevents.
    if (!isReadable(space, addPtr(buffer, count), chunk) ||
        !space.copyOut(local, addPtr(buffer, count), chunk)) {
      // A short write if some of the buffer was written before the unmapped page, as a caller with
      // a partially valid buffer should see; an error only if nothing was.
      if (!count) {
        return SystemCallError::kAccess;
      }

      break;
    }

    desktop::debugWrite(local, chunk);
    count += chunk;
  }

  space.copyIn(written, &count, sizeof(count));
  return SystemCallError::kSuccess;
}

SystemCallError debugConsoleRelease() {
  consoleRelease();
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

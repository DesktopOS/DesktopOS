/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
#include <internal/console.h>
#include <internal/io.h>
#include <private/kernel.h>
#include <private/process.h>

// The kernel side of common-include/base/system/console.h.
namespace desktop::kernel::syscall {

// Anything larger is written in several passes. The buffer is a kernel stack local, and the kernel
// stack is four pages, most of which the exception unwinder needs.
constexpr size_t kMaxWriteLength = 256;

SystemCallError write(long descriptor, const void *buffer, size_t length, size_t *written) {
  // There is no descriptor table yet. Standard output and standard error both reach the console,
  // which is the only thing a program can write to; anything else is refused rather than silently
  // going there too.
  if ((descriptor != 1) && (descriptor != 2)) {
    return SystemCallError::kBadFile;
  }

  if (!isUserRange(buffer, length)) {
    return SystemCallError::kAccess;
  }

  if (!console::isInitialized()) {
    return SystemCallError::kAccess;
  }

  auto &space = currentProcess()->addressSpace();
  auto root = space.root();

  if (!isWritable(space, written)) {
    return SystemCallError::kAccess;
  }

  size_t count = 0;

  while (count < length) {
    char local[kMaxWriteLength];
    auto chunk = std::min(length - count, sizeof(local));

    // A chunk at a time rather than the whole buffer up front. The length is whatever the caller
    // said, and proving a terabyte of it readable -- which for a reservation means producing every
    // page of it -- would be the call doing the damage the check is there to prevent.
    if (!isReadable(space, addPtr(buffer, count), chunk) ||
        !copyFromUserAddressSpace(root, local, addPtr(buffer, count), chunk)) {
      // A short write if some of the buffer made it out before the unmapped page, which is what a
      // caller passing a partly valid buffer should see, and the error only if none of it did.
      if (!count) {
        return SystemCallError::kAccess;
      }

      break;
    }

    console::write(local, chunk);
    count += chunk;
  }

  copyToUserAddressSpace(root, written, &count, sizeof(count));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

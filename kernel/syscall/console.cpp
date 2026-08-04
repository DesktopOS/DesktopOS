/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/kernel.h>
#include <base/system/systemcall.h>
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

  if (!isUserRange(buffer, length) || !isUserRange(written, sizeof(*written))) {
    return SystemCallError::kAccess;
  }

  if (!Console) {
    return SystemCallError::kAccess;
  }

  auto root = currentPcb()->currentProcess->getPageDirectory();

  if (!userPhysicalAddress(root, written)) {
    return SystemCallError::kAccess;
  }

  size_t count = 0;

  while (count < length) {
    char local[kMaxWriteLength];
    auto chunk = std::min(length - count, sizeof(local));

    if (!copyFromUserAddressSpace(root, local, addPtr(buffer, count), chunk)) {
      // A short write if some of the buffer made it out before the unmapped page, which is what a
      // caller passing a partly valid buffer should see, and the error only if none of it did.
      if (!count) {
        return SystemCallError::kAccess;
      }

      break;
    }

    Console->write(local, chunk);
    count += chunk;
  }

  copyToUserAddressSpace(root, written, &count, sizeof(count));
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall

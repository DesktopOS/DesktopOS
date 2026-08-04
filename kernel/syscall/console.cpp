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

long write(long descriptor, const void *buffer, size_t length) {
  // There is no descriptor table yet. Standard output and standard error both reach the console,
  // which is the only thing a program can write to; anything else is refused rather than silently
  // going there too.
  if ((descriptor != 1) && (descriptor != 2)) {
    return -kSystemCallErrorBadFile;
  }

  if (!isUserRange(buffer, length)) {
    return -kSystemCallErrorAccess;
  }

  if (!Console) {
    return -kSystemCallErrorAccess;
  }

  auto root = currentPcb()->currentProcess->getPageDirectory();
  size_t written = 0;

  while (written < length) {
    char local[kMaxWriteLength];
    auto chunk = std::min(length - written, sizeof(local));

    if (!copyFromUserAddressSpace(root, local, addPtr(buffer, written), chunk)) {
      // Report a short write if some of the buffer made it out before the unmapped page, which is
      // what a caller passing a partly valid buffer should see.
      return written ? static_cast<long>(written) : -kSystemCallErrorAccess;
    }

    Console->write(local, chunk);
    written += chunk;
  }

  return static_cast<long>(written);
}
} // namespace desktop::kernel::syscall

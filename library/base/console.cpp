/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console output
 *   Desktop Base Library
 **********************************************************/
#include <base/console.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

namespace desktop::base {

// Over the C library rather than over the system call directly. A program that mixes these with
// printf would otherwise see its output out of order: printf buffers, and a write that went
// straight to the trap would overtake whatever was still sitting in the buffer.
SystemCallError write(const void *buffer, size_t length, size_t *written) {
  auto count = ::write(STDOUT_FILENO, buffer, length);

  // The C library reports failure as -1 with errno set; this interface returns the error itself, so
  // that a caller has one value to test rather than two. The cast is well defined for an errno this
  // enumeration does not name, and such a value reaching here would mean the C library failed in a
  // way the kernel underneath it cannot.
  if (count < 0) {
    return static_cast<SystemCallError>(errno);
  }

  if (written) {
    *written = static_cast<size_t>(count);
  }

  return SystemCallError::kSuccess;
}

SystemCallError write(const char *text, size_t *written) {
  return write(text, strlen(text), written);
}
} // namespace desktop::base

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console output
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>

namespace desktop::base {

// Writes to the console. The number of bytes written is stored through `written` when one is given,
// and can be short. Output is interleaved correctly with printf: both go through the same C library
// stream.
//
// Over the C library rather than over the system call, so the error is the C library's errno rather
// than one the kernel chose; SystemCallError is what it is spelled as either way, which is the
// point of a program seeing one convention.
//
// Inline because that is all it is: the C library call is already the exported symbol, and a
// definition in the base library would be a second one that exists only to reach it.
inline SystemCallError write(const void *buffer, size_t length, size_t *written = nullptr) {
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

// Writes a null terminated string, not including the terminator.
inline SystemCallError write(const char *text, size_t *written = nullptr) {
  return write(text, strlen(text), written);
}
} // namespace desktop::base

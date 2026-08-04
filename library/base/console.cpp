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
long write(const void *buffer, unsigned long length) {
  auto written = ::write(STDOUT_FILENO, buffer, length);

  // The C library reports failure as -1 with errno set; this interface returns the negated error
  // itself, so that a caller has one value to test rather than two.
  return (written < 0) ? -errno : written;
}

long write(const char *text) { return write(text, strlen(text)); }
} // namespace desktop::base

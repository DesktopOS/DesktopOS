/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console output
 *   Desktop Base Library
 **********************************************************/
#include <base/console.h>
#include <base/string.h>
#include <syscall.h>

namespace desktop::base {

long write(const void *buffer, unsigned long length) {
  return systemCall(kSystemCallWrite, reinterpret_cast<long>(buffer), static_cast<long>(length));
}

long write(const char *text) { return write(text, stringLength(text)); }
} // namespace desktop::base

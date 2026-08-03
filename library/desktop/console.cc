/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console output
 *   Desktop Core Library
 **********************************************************/
#include <desktop/console.h>
#include <desktop/string.h>
#include <syscall.h>

namespace desktop {

long write(const void *buffer, unsigned long length) {
  return systemCall(kSystemCallWrite, reinterpret_cast<long>(buffer), static_cast<long>(length));
}

long write(const char *text) { return write(text, stringLength(text)); }
} // namespace desktop

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process control
 *   Desktop Base Library
 **********************************************************/
#include <base/process.h>
#include <syscall.h>

namespace desktop::base {

void exit(long code) {
  systemCall(kSystemCallExit, code);

  // Not reached: the kernel does not return from an exit. Looping rather than falling off the end
  // of a function declared not to return.
  for (;;) {
  }
}
} // namespace desktop::base

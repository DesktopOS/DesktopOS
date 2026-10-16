/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   System call entry
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/exception.h>
#include <base/system/kernel.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/syscall.h>

// The architecture-specific part of system calls: reading the number and arguments from the trap
// frame and writing the result back. The rest is portable: call numbers and argument types are
// generated from common-include/base/system by tools/syscalls.py, and the handlers are in
// kernel/syscall.
//
// A call arrives as an svc, an ordinary synchronous exception from a lower exception level, so it
// uses the common exception frame and arrives through exceptionDispatch. There is no separate entry
// path or gate; ESR_EL1's exception class distinguishes it from a fault.
namespace desktop::kernel {

void systemCallHandler(TrapFrame *frame) {
  // AAPCS64 argument order, with the call number in x8 as on Linux, since eight arguments and a
  // number would not otherwise fit in the available registers. Unused argument registers are not
  // read.
  const uint64_t arguments[] = {frame->x[0], frame->x[1], frame->x[2],
                                frame->x[3], frame->x[4], frame->x[5]};

  auto result = static_cast<uint64_t>(syscall::dispatch(frame->x[8], arguments));

  // A call that replaced the thread's state, as threadContinue does, returns nothing over it.
  if (!currentThread()->takeKeepFrame()) {
    frame->x[0] = result;
  }
}
} // namespace desktop::kernel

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
// systemCallEntry in kernel.S builds the common exception frame from what syscall leaves in
// registers, so nothing here depends on how the call arrived.
namespace desktop::kernel {

void systemCallHandler(TrapFrame *frame) {
  // System V order with r10 in place of rcx, as documented in
  // common-include/base/system/systemcall.h. Unused argument registers are not read.
  const uint64_t arguments[] = {frame->rdi, frame->rsi, frame->rdx,
                                frame->r10, frame->r8,  frame->r9};

  auto result = static_cast<uint64_t>(syscall::dispatch(frame->rax, arguments));

  // A call that replaced the thread's state, as threadContinue does, returns nothing over it.
  if (!currentThread()->takeKeepFrame()) {
    frame->rax = result;
  }
}
} // namespace desktop::kernel

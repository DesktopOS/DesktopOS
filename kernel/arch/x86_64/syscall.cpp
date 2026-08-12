/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System call entry
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/exception.h>
#include <base/system/kernel.h>
#include <kernel/kernel.h>
#include <kernel/syscall.h>

// The whole of what an architecture has to supply for system calls: taking the number and the
// arguments out of the trap frame and putting the result back. Everything past this point is
// portable -- which call a number names and what type each argument register holds are generated
// from common-include/base/system by tools/syscalls.py, and the handlers themselves are in
// kernel/syscall.
//
// systemCallEntry, in kernel.S, is what reaches here. It is the ordinary exception entry: a call
// arrives through int 0x80 on a descriptor privilege level 3 trap gate, so the frame it builds is
// the same one every exception builds, and nothing here needs to know that.
namespace desktop::kernel {

void systemCallHandler(TrapFrame *frame) {
  // System V order with r10 standing in for rcx, as common-include/base/system/systemcall.h
  // documents. Registers past what the call takes are not read, so a caller that left them alone
  // is not doing anything wrong.
  const uint64_t arguments[] = {frame->rdi, frame->rsi, frame->rdx,
                                frame->r10, frame->r8,  frame->r9};

  frame->rax = static_cast<uint64_t>(syscall::dispatch(frame->rax, arguments));
}
} // namespace desktop::kernel

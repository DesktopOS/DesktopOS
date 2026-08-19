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
// A call arrives as an svc, which is an ordinary synchronous exception from a lower exception
// level, so the frame it builds is the one every exception builds and exceptionDispatch is what
// reaches here. There is no separate entry path and no gate to give a privilege level to: what
// makes svc legal from EL0 is that it is the instruction for asking, and the exception class in
// ESR_EL1 is what distinguishes it from a fault.
namespace desktop::kernel {

void systemCallHandler(TrapFrame *frame) {
  // AAPCS64 argument order, with the call number in x8 rather than in an argument register --
  // Linux's arrangement, and the reason for it is the same: eight arguments and a number would not
  // otherwise fit in the registers a call may use. Registers past what the call takes are not read,
  // so a caller that left them alone is not doing anything wrong.
  const uint64_t arguments[] = {frame->x[0], frame->x[1], frame->x[2],
                                frame->x[3], frame->x[4], frame->x[5]};

  frame->x[0] = static_cast<uint64_t>(syscall::dispatch(frame->x[8], arguments));
}
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread context construction
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/exception.h>
#include <arch/gic.h>
#include <cstring>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>

namespace desktop::kernel {
namespace {
// SPSR_EL1's mode field. EL1h is the kernel, running on SP_EL1; EL0t is user mode, running on
// SP_EL0. The DAIF bits are left clear in both, so a thread starts with interrupts enabled -- what
// keeps them out while the kernel needs them out is the priority mask, not this.
constexpr uint64_t kSpsrKernelMode = 0x5;
constexpr uint64_t kSpsrUserMode = 0x0;
} // namespace

// The state a thread is resumed from, which is the trap frame a return from exception would have
// popped had the thread ever been interrupted. Every line of it is the instruction set's: the frame
// layout, the processor state to resume with, and the register the entry argument arrives in.
//
// The last two words are what makes a thread that has never run indistinguishable from one that
// has. switchThread in kernel.S ends by popping a frame pointer and a return address and returning
// through it, so a new thread is given a return address of exceptionReturn -- and lands in exactly
// the code every other thread leaves the kernel through.
void Thread::prepareKernelStack() {
  auto top = reinterpret_cast<uintptr_t>(kernelStackPointer_) & ~15UL;

  auto frame = reinterpret_cast<TrapFrame *>(top - sizeof(TrapFrame));
  memset(frame, 0, sizeof(*frame));

  // A cleared floating point image is not a valid starting state on x86-64, where the control word
  // means round-to-zero with nothing masked. AArch64's FPCR is round-to-nearest with everything
  // masked when clear, so these are zero -- named rather than left out, because which one it is is
  // not something to have to work out again.
  frame->fpu.fpcr = kInitialFpcr;
  frame->fpu.fpsr = kInitialFpsr;

  // A thread starts at passive level. This is not a field a cleared frame can be left with either:
  // the priority mask is zero when cleared, and zero is the mask that admits nothing -- so a new
  // thread would begin life at the highest protection level and panic at the first lock it took.
  frame->previousIrql = priorityForIrql(Irql::kNormal);

  // What decides the shape of the frame is whether there is a kernel function to enter, not which
  // process the thread belongs to. The trampoline reads function_ and context_, so a thread without
  // one has nothing for it to do.
  if (function_) {
    frame->elr = reinterpret_cast<uintptr_t>(kernelThreadStart);
    frame->spsr = kSpsrKernelMode;

    // SP_EL0 is where this port keeps the thread that is running, and the trap return restores it
    // from here like everything else. A kernel thread never leaves EL1, so the register is only
    // ever that -- where a user thread's frame carries the stack it left EL0 on, and the vector
    // entry writes the thread over it on the way back in.
    frame->sp = reinterpret_cast<uintptr_t>(this);
  } else {
    // A user thread needs no trampoline: the return from exception restores the mode as well as the
    // stack pointer, so giving it EL0t is the whole of the privilege change. x0 is where AAPCS64
    // puts the first argument, which is what carries the context to the entry point.
    frame->elr = reinterpret_cast<uintptr_t>(entryPoint_);
    frame->spsr = kSpsrUserMode;
    frame->sp = reinterpret_cast<uintptr_t>(userStackTop_);
    frame->x[0] = reinterpret_cast<uintptr_t>(context_);
  }

  auto resume = reinterpret_cast<uintptr_t *>(frame) - 2;
  resume[0] = 0;
  resume[1] = reinterpret_cast<uintptr_t>(exceptionReturn);
  kernelStackPointer_ = resume;
}
} // namespace desktop::kernel

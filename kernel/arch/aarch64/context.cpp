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
// SPSR_EL1 mode values. EL1h is the kernel on SP_EL1; EL0t is user mode on SP_EL0. DAIF is left
// clear in both, so threads start with interrupts enabled; the priority mask is what keeps them out
// when needed.
constexpr uint64_t kSpsrKernelMode = 0x5;
constexpr uint64_t kSpsrUserMode = 0x0;
} // namespace

// Builds the state a thread is first resumed from: the trap frame an exception return would pop.
// The frame layout, processor state and argument register are all architecture-specific.
//
// The last two words make a new thread indistinguishable from one that has run. switchThread in
// kernel.S ends by popping a frame pointer and return address and returning through them, so a new
// thread gets exceptionReturn as its return address and leaves through the same code as every other
// thread.
void Thread::prepareKernelStack() {
  auto top = reinterpret_cast<uintptr_t>(kernelStackPointer_) & ~15UL;

  auto frame = reinterpret_cast<TrapFrame *>(top - sizeof(TrapFrame));
  memset(frame, 0, sizeof(*frame));

  // A zeroed FP image is not valid on x86-64, where it means round-to-zero with nothing masked.
  // AArch64's FPCR is round-to-nearest with everything masked when zero, so this is zero, but named
  // explicitly.
  frame->fpu.fpcr = kInitialFpcr;
  frame->fpu.fpsr = kInitialFpsr;

  // Threads start at passive level. A zeroed field would not work: a zero priority mask admits
  // nothing, so the thread would start at the highest protection level and panic at its first lock.
  frame->previousIrql = priorityForIrql(Irql::kNormal);

  // The frame's shape depends on whether there is a kernel function to enter, not on the process.
  // The trampoline reads function_ and context_, which a user thread does not have.
  if (function_) {
    frame->elr = reinterpret_cast<uintptr_t>(kernelThreadStart);
    frame->spsr = kSpsrKernelMode;

    // This port keeps the running thread in SP_EL0, which the trap return restores from here. A
    // kernel thread never leaves EL1, so the register always holds the thread; a user thread's
    // frame instead holds its EL0 stack, and the vector entry overwrites it with the thread on the
    // way back in.
    frame->sp = reinterpret_cast<uintptr_t>(this);
  } else {
    // A user thread needs no trampoline: the exception return restores the mode and stack pointer,
    // so setting EL0t is the whole privilege change. x0, the AAPCS64 first argument register,
    // carries the context to the entry point.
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

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Thread context construction
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/descriptor.h>
#include <cstring>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>

namespace desktop::kernel {

// Builds the state a thread is first resumed from: the trap frame an interrupt return would pop.
// Kept here rather than with the rest of Thread because it is all architecture-specific: the frame
// layout, segment selectors, flags and argument register.
void Thread::prepareKernelStack() {
  // After the trap return, the stack top is 16 bytes below the top of the stack.
  uintptr_t top = reinterpret_cast<uintptr_t>(kernelStackPointer_ - 1);

  // Clear the top of the stack where execution begins.
  *kernelStackPointer_-- = 0;
  *kernelStackPointer_-- = 0;

  auto frameAddress =
      (reinterpret_cast<uintptr_t>(kernelStackPointer_) - sizeof(TrapFrame)) & ~uintptr_t{63};
  kernelStackPointer_ = reinterpret_cast<uintptr_t *>(frameAddress);
  auto *frame = reinterpret_cast<TrapFrame *>(frameAddress);
  memset(frame, 0, sizeof(*frame));

  // Mark x87 and SSE present so XRSTOR loads the explicit default control registers.
  frame->fpu.xstateBv = 3;
  frame->fpu.controlWord = kInitialControlWord;
  frame->fpu.mxcsr = kInitialMxcsr;

  // CPUID, IF, and the reserved bit 1. IOPL stays zero, so user threads cannot access I/O ports or
  // the interrupt flag.
  frame->rflags = 0x200202;

  // The frame's shape depends on whether there is a kernel function to enter, not on the process.
  // The trampoline reads function_ and context_, which a user thread does not have.
  if (function_) {
    // The thread starts with rsp 16 bytes below the top of the stack.
    frame->rsp = top;
    frame->cs = kKernelCodeSelector;
    frame->ss = kKernelDataSelector;
    frame->rip = reinterpret_cast<uintptr_t>(kernelThreadStart);
  } else {
    // A user thread needs no trampoline: the iretq ending every trap return pops cs and ss, so ring
    // three selectors are the whole privilege change. It also restores rdi from the frame, which
    // carries the argument to the entry point.
    frame->rsp = reinterpret_cast<uintptr_t>(userStackTop_);
    frame->rdi = reinterpret_cast<uintptr_t>(context_);
    frame->cs = kUserCodeSelector;
    frame->ss = kUserDataSelector;
    frame->rip = reinterpret_cast<uintptr_t>(entryPoint_);
  }
}

} // namespace desktop::kernel

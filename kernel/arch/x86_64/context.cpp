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

// The initial state a thread is resumed from, which is the trap frame a return from an interrupt
// would have popped had the thread ever been interrupted. It lives here rather than beside the rest
// of Thread because every line of it is the instruction set's: the frame layout, the segment
// selectors, the flags word and the register the entry argument arrives in.
void Thread::prepareKernelStack() {
  // The top of the stack after returning from the trap is 16 bytes from the top of the stack.
  uintptr_t top = reinterpret_cast<uintptr_t>(kernelStackPointer_ - 1);

  // Erase top of stack where execution will begin.
  *kernelStackPointer_-- = 0;
  *kernelStackPointer_-- = 0;

  // Align stack pointer down to 16 byte alignment.
  --kernelStackPointer_;

  // Allocate trap frame on stack.
  TrapFrame *frame;
  kernelStackPointer_ -= sizeof(*frame) / sizeof(uintptr_t);

  // Clear trap frame.
  frame = reinterpret_cast<TrapFrame *>(kernelStackPointer_);
  memset(frame, 0, sizeof(*frame));

  // A cleared floating point image is not a valid starting state. The trap return reloads the x87
  // control word and mxcsr from it wholesale, and zero in either means round to zero with every
  // exception unmasked -- so the thread's first inexact result would fault rather than round.
  frame->fpu.controlWord = kInitialControlWord;
  frame->fpu.mxcsr = kInitialMxcsr;

  // CPUID, IF, and reserved 1 in bit 1. IOPL stays at zero, so a user thread cannot touch the I/O
  // ports or the interrupt flag.
  frame->rflags = 0x200202;

  // What decides the shape of the frame is whether there is a kernel function to enter, not which
  // process the thread belongs to. The trampoline reads function_ and context_, so a thread without
  // one has nothing for it to do.
  if (function_) {
    // Thread execution begins with rsp 16 bytes from the top of the stack.
    frame->rsp = top;
    frame->cs = kKernelCodeSelector;
    frame->ss = kKernelDataSelector;
    frame->rip = reinterpret_cast<uintptr_t>(kernelThreadStart);
  } else {
    // A user thread needs no entry trampoline: the iretq that ends every trap return already pops
    // cs and ss, so giving it ring three selectors is the whole of the privilege change. It also
    // restores rdi from the frame, which is what carries the argument to the entry point.
    frame->rsp = reinterpret_cast<uintptr_t>(userStackTop_);
    frame->rdi = reinterpret_cast<uintptr_t>(context_);
    frame->cs = kUserCodeSelector;
    frame->ss = kUserDataSelector;
    frame->rip = reinterpret_cast<uintptr_t>(entryPoint_);
  }
}

} // namespace desktop::kernel

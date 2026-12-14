/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread context construction
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/descriptor.h>
#include <cstring>
#include <kernel/exception.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/sampling.h>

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

    // Its state until it first runs; see Thread::userFrame.
    userFrame_ = frame;
  }
}

namespace {
// The flags a thread may set: the arithmetic flags, TF, DF, AC and ID. IF is always set and bit 1
// is reserved as one; IOPL, NT, RF and VM would hand ring three what it must not have.
constexpr uint64_t kUserFlags = 0x240dd5;
constexpr uint64_t kRequiredFlags = 0x202;
constexpr uint64_t kTrapFlag = 0x100;

// What XSAVE records when the processor reports no MXCSR mask: the default from the SDM.
constexpr uint32_t kDefaultMxcsrMask = 0xffbf;
} // namespace

void readGeneralState(const TrapFrame &frame, uintptr_t threadPointer, ThreadGeneralState &state) {
  state = {};
  state.rax = frame.rax;
  state.rbx = frame.rbx;
  state.rcx = frame.rcx;
  state.rdx = frame.rdx;
  state.rsi = frame.rsi;
  state.rdi = frame.rdi;
  state.rbp = frame.rbp;
  state.rsp = frame.rsp;
  state.r8 = frame.r8;
  state.r9 = frame.r9;
  state.r10 = frame.r10;
  state.r11 = frame.r11;
  state.r12 = frame.r12;
  state.r13 = frame.r13;
  state.r14 = frame.r14;
  state.r15 = frame.r15;
  state.rip = frame.rip;
  state.rflags = frame.rflags;
  state.threadPointer = threadPointer;
}

bool writeGeneralState(TrapFrame &frame, const ThreadGeneralState &state) {
  // iretq to a non-canonical rip faults in ring zero, and the thread pointer is loaded into the fs
  // base, which refuses one too. A thread pointer of zero is allowed: threads start with it.
  if (!isUserRange(reinterpret_cast<void *>(state.rip), 1) ||
      (state.threadPointer && !isUserRange(reinterpret_cast<void *>(state.threadPointer), 1))) {
    return false;
  }

  frame.rax = state.rax;
  frame.rbx = state.rbx;
  frame.rcx = state.rcx;
  frame.rdx = state.rdx;
  frame.rsi = state.rsi;
  frame.rdi = state.rdi;
  frame.rbp = state.rbp;
  frame.rsp = state.rsp;
  frame.r8 = state.r8;
  frame.r9 = state.r9;
  frame.r10 = state.r10;
  frame.r11 = state.r11;
  frame.r12 = state.r12;
  frame.r13 = state.r13;
  frame.r14 = state.r14;
  frame.r15 = state.r15;
  frame.rip = state.rip;
  frame.rflags = (state.rflags & kUserFlags) | kRequiredFlags;
  return true;
}

uintptr_t threadPointerOf(const ThreadGeneralState &state) { return state.threadPointer; }

void readVectorState(const TrapFrame &frame, ThreadVectorState &state) {
  readVectorState(frame.fpu, state);
}

bool writeVectorState(TrapFrame &frame, const ThreadVectorState &state) {
  return writeVectorState(frame.fpu, state);
}

void readVectorState(const FpuState &fpu, ThreadVectorState &state) {
  state = {};
  state.controlWord = fpu.controlWord;
  state.statusWord = fpu.statusWord;
  state.tagWord = fpu.tagWord;
  state.opcode = fpu.opcode;
  state.instructionPointer = fpu.instructionPointer;
  state.dataPointer = fpu.dataPointer;
  state.mxcsr = fpu.mxcsr;
  state.mxcsrMask = fpu.mxcsrMask ? fpu.mxcsrMask : kDefaultMxcsrMask;
  static_assert(sizeof(state.st) == sizeof(fpu.st));
  static_assert(sizeof(state.xmm) == sizeof(fpu.xmm));
  static_assert(sizeof(state.ymmHigh) == sizeof(fpu.ymmHigh));
  memcpy(state.st, fpu.st, sizeof(state.st));
  memcpy(state.xmm, fpu.xmm, sizeof(state.xmm));

  // A component XSAVE left in its initial state is not written, so its bytes are stale: read zeros.
  if (fpu.xstateBv & 4) {
    memcpy(state.ymmHigh, fpu.ymmHigh, sizeof(state.ymmHigh));
  }
}

bool writeVectorState(FpuState &fpu, const ThreadVectorState &state) {
  // A reserved MXCSR bit makes XRSTOR fault, and it runs in ring zero on the way out.
  auto mask = fpu.mxcsrMask ? fpu.mxcsrMask : kDefaultMxcsrMask;
  if (state.mxcsr & ~mask) {
    return false;
  }

  fpu.controlWord = state.controlWord;
  fpu.statusWord = state.statusWord;
  fpu.tagWord = state.tagWord;
  fpu.opcode = state.opcode;
  fpu.instructionPointer = state.instructionPointer;
  fpu.dataPointer = state.dataPointer;
  fpu.mxcsr = state.mxcsr;
  memcpy(fpu.st, state.st, sizeof(fpu.st));
  memcpy(fpu.xmm, state.xmm, sizeof(fpu.xmm));
  memcpy(fpu.ymmHigh, state.ymmHigh, sizeof(fpu.ymmHigh));

  // Every component written is now explicit, so XRSTOR loads it rather than its initial state.
  fpu.xstateBv |= 7;
  return true;
}

bool readSingleStep(const TrapFrame &frame, const Thread &) { return frame.rflags & kTrapFlag; }

// Long mode pushes the stack pointer on every interrupt, from ring zero too, so the frame has the
// interrupted code's whichever ring it was in.
FrameLocation locateFrame(const TrapFrame &frame) {
  return {frame.rip, frame.rbp, frame.rsp, (frame.cs & 3) != 0};
}

// The scheduler interrupt saves the stack pointer with nothing pushed below the frame.
const TrapFrame &switchedFrame(const uintptr_t *stackPointer) {
  return *reinterpret_cast<const TrapFrame *>(stackPointer);
}

// The trap flag is the thread's own: it is restored with the rest of rflags, and raises a
// single-step exception after each instruction for as long as it stays set.
void writeSingleStep(TrapFrame &frame, Thread &, bool step) {
  frame.rflags = step ? (frame.rflags | kTrapFlag) : (frame.rflags & ~kTrapFlag);
}
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread context construction
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/exception.h>
#include <arch/gic.h>
#include <cstring>
#include <kernel/exception.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/sampling.h>

namespace desktop::kernel {
namespace {
// SPSR_EL1 mode values. EL1h is the kernel on SP_EL1; EL0t is user mode on SP_EL0. DAIF is left
// clear in both, so threads start with interrupts enabled; the priority mask is what keeps them out
// when needed.
constexpr uint64_t kSpsrKernelMode = 0x5;
constexpr uint64_t kSpsrUserMode = 0x0;
} // namespace

bool PrivilegedAccessNever;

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

  // Threads start at passive level.
  frame->previousIrql = static_cast<uint64_t>(Irql::kNormal);

  // The frame's shape depends on whether there is a kernel function to enter, not on the process.
  // The trampoline reads function_ and context_, which a user thread does not have.
  if (function_) {
    frame->elr = reinterpret_cast<uintptr_t>(kernelThreadStart);
    frame->spsr = kSpsrKernelMode | (PrivilegedAccessNever ? kSpsrPan : 0);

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

    // Its state until it first runs; see Thread::userFrame.
    userFrame_ = frame;
  }

  auto resume = reinterpret_cast<uintptr_t *>(frame) - 2;
  resume[0] = 0;
  resume[1] = reinterpret_cast<uintptr_t>(exceptionReturn);
  kernelStackPointer_ = resume;
}

namespace {
// The condition flags, the only part of PSTATE a thread may set. The rest of SPSR_EL1 keeps what
// the thread entered with, which keeps it in EL0t with interrupts unmasked.
constexpr uint64_t kConditionFlags = 0xf0000000;
} // namespace

void readGeneralState(const TrapFrame &frame, uintptr_t threadPointer, ThreadGeneralState &state) {
  state = {};
  memcpy(state.x, frame.x, sizeof(state.x));
  state.sp = frame.sp;
  state.pc = frame.elr;
  state.pstate = frame.spsr & kConditionFlags;
  state.threadPointer = threadPointer;
}

bool writeGeneralState(TrapFrame &frame, const ThreadGeneralState &state) {
  if (!isUserRange(reinterpret_cast<void *>(state.pc), 1) ||
      (state.threadPointer && !isUserRange(reinterpret_cast<void *>(state.threadPointer), 1))) {
    return false;
  }

  memcpy(frame.x, state.x, sizeof(frame.x));
  frame.sp = state.sp;
  frame.elr = state.pc;
  frame.spsr = (frame.spsr & ~kConditionFlags) | (state.pstate & kConditionFlags);
  return true;
}

uintptr_t threadPointerOf(const ThreadGeneralState &state) { return state.threadPointer; }

void readVectorState(const TrapFrame &frame, ThreadVectorState &state) {
  state = {};
  static_assert(sizeof(state.q) == sizeof(frame.fpu.q));
  memcpy(state.q, frame.fpu.q, sizeof(state.q));
  state.fpsr = frame.fpu.fpsr;
  state.fpcr = frame.fpu.fpcr;
}

bool writeVectorState(TrapFrame &frame, const ThreadVectorState &state) {
  memcpy(frame.fpu.q, state.q, sizeof(frame.fpu.q));
  frame.fpu.fpsr = state.fpsr;
  frame.fpu.fpcr = state.fpcr;
  return true;
}

// Software step is armed on the way back to EL0 for a thread with the flag set; see
// exceptionReturn in vectors.S.
bool readSingleStep(const TrapFrame &, const Thread &thread) { return thread.singleStep(); }

void writeSingleStep(TrapFrame &, Thread &thread, bool step) { thread.setSingleStep(step); }

// The frame's sp is SP_EL0, which holds the running thread while the kernel runs. The kernel's own
// stack is SP_EL1, which the vector moved down by exactly one frame before storing it.
FrameLocation locateFrame(const TrapFrame &frame) {
  if (fromUserMode(&frame)) {
    return {frame.elr, frame.x[29], frame.sp, true};
  }

  return {frame.elr, frame.x[29], reinterpret_cast<uintptr_t>(&frame) + sizeof(TrapFrame), false};
}

// switchThread saves the stack pointer below the frame and the frame record it pushes.
const TrapFrame &switchedFrame(const uintptr_t *stackPointer) {
  return *reinterpret_cast<const TrapFrame *>(stackPointer + 2);
}
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Saved machine state
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {
// Floating point and SIMD state. Saved in the trap frame rather than excluded from the kernel with
// -mgeneral-regs-only, because the same flags apply to llvm-libc, whose math cannot be compiled
// without floating point, so an interrupt can land in code using these registers.
struct FpuState {
  uint128_t q[32];
  uint32_t fpsr;
  uint32_t fpcr;
};

static_assert(sizeof(FpuState) == 520);

// Round to nearest with all exceptions masked, FPCR's reset value. As on x86-64, the trap return
// reloads the register in full, so the saved image must be valid.
constexpr uint32_t kInitialFpcr = 0;
constexpr uint32_t kInitialFpsr = 0;

// What the vector table pushes and an exception return pops. x0-x18 are the caller-saved registers
// a handler may clobber; x19-x28 are saved here too, since an exception is not a function call and
// nothing has spilled them, and a thread switch needs nothing beyond the frame.
struct TrapFrame {
  uint64_t x[31]; // x0-x30

  // Pads fpu to the 16-byte alignment stp q0, q1 requires.
  uint64_t unused;

  FpuState fpu;

  // ESR_EL1 and FAR_EL1: the exception's syndrome and faulting address.
  //
  // Separate fields rather than a union as on x86-64, where an entry carries either an error code
  // or a protection level (the vectors the local controller delivers save a level; exceptions
  // carry a code). Here every exception saves both.
  uint64_t errorCode;
  uint64_t faultAddress;

  // The interrupted code's protection level, an Irql, from the control block; the return path puts
  // it back, and the priority mask with it (kernel/interrupt-levels.md).
  //
  // This makes the protection level part of the thread's context: a switch happens inside an
  // interrupt and returns on another thread's stack, so the level must travel with the frame.
  uint64_t previousIrql;

  // Pads the frame to a multiple of 16, which the stack pointer must be on entry (enforced by
  // SCTLR_EL1.SA).
  uint64_t reserved;

  // State restored by the exception return: resume address, processor state, and the interrupted
  // code's stack pointer (SP_EL0; the handler runs on SP_EL1, where this frame is).
  uint64_t elr;
  uint64_t spsr;
  uint64_t sp;
} Packed(8);

// stp/ldp of a q register pair faults on a misaligned address. The vector entry aligns the stack
// pointer to 16 before storing anything, so this offset is all the layout must guarantee.
static_assert(offsetof(TrapFrame, fpu) % 16 == 0);
static_assert(sizeof(TrapFrame) % 16 == 0);

// Whether the processors implement Privileged Access Never and run with it: EL1 faults on reading
// or writing a page EL0 can reach, as SMAP makes ring zero fault on x86-64. Set once, by
// enablePrivilegedAccessNever on the boot processor, before any thread is prepared.
//
// SCTLR_EL1.SPAN is clear, so taking an exception to EL1 sets PSTATE.PAN and the exception return
// puts back whatever the frame's SPSR says. Code entered by an exception return without having
// taken one, as a new kernel thread is, has PAN only if its SPSR says so; see
// Thread::prepareKernelStack.
extern bool PrivilegedAccessNever;

// PSTATE.PAN's place in SPSR_EL1.
constexpr uint64_t kSpsrPan = uint64_t{1} << 22;
} // namespace desktop::kernel

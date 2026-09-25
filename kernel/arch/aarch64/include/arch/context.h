/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Saved machine state
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {
// AAPCS64 callee-saved registers. A context switch through a function call only needs to save
// these, since the compiler has already spilled everything else at the call site.
struct NvContext {
  uint64_t x19;
  uint64_t x20;
  uint64_t x21;
  uint64_t x22;
  uint64_t x23;
  uint64_t x24;
  uint64_t x25;
  uint64_t x26;
  uint64_t x27;
  uint64_t x28;
  uint64_t fp; // x29
  uint64_t lr; // x30
  uint64_t sp;
};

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
// a handler may clobber; x19-x28 are saved here too rather than in NvContext, since an exception is
// not a function call and nothing has spilled them.
struct TrapFrame {
  uint64_t x[31]; // x0-x30

  // Pads fpu to the 16-byte alignment stp q0, q1 requires.
  uint64_t unused;

  FpuState fpu;

  // ESR_EL1 and FAR_EL1: the exception's syndrome and faulting address.
  //
  // Separate fields rather than a union as on x86-64, where an entry carries either an error code
  // or a protection level (only the scheduler vector saves a level). Here every exception saves
  // both.
  uint64_t errorCode;
  uint64_t faultAddress;

  // ICC_PMR_EL1 when the exception was taken: the interrupted code's protection level. Stored raw,
  // since the return path just restores it.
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
} // namespace desktop::kernel

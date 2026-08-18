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
// The callee-saved registers, as AAPCS64 defines them. A context switch that goes through a normal
// function call has to save exactly these and nothing else, because the compiler has already
// spilled everything else at the call site.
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

// The floating point and SIMD state. Saved on the trap frame rather than kept out of the kernel
// with -mgeneral-regs-only, because these flags reach llvm-libc too and its math cannot be compiled
// without floating point -- so an interrupt can always land on code that is using these registers.
struct FpuState {
  uint128_t q[32];
  uint32_t fpsr;
  uint32_t fpcr;
};

static_assert(sizeof(FpuState) == 520);

// Round to nearest with every exception masked, which is what FPCR reads as out of reset. A cleared
// image is not a valid starting state for the same reason it is not on x86-64: the trap return
// reloads the register wholesale.
constexpr uint32_t kInitialFpcr = 0;
constexpr uint32_t kInitialFpsr = 0;

// What the vector table pushes, and what a return from exception pops. x0-x18 are the caller-saved
// registers AAPCS64 lets a handler destroy; x19-x28 are saved here as well rather than in NvContext
// because an exception is not a function call and has no callee to have spilled them.
struct TrapFrame {
  uint64_t x[31]; // x0-x30

  // Pads fpu up to the 16 byte alignment stp q0, q1 requires of it.
  uint64_t unused;

  FpuState fpu;

  // ESR_EL1 and FAR_EL1, which say what the exception was and what address caused it. errorCode
  // shares its storage with the interrupt protection level to return to, exactly as the x86-64
  // frame does: an entry is one or the other, never both.
  union {
    uint64_t errorCode;
    uint64_t previousIrql;
  };
  uint64_t faultAddress;

  // The state a return from exception restores: where to resume, the processor state to resume
  // with, and the stack pointer the interrupted code was using. SP_EL0 rather than the handler's
  // own stack, which is SP_EL1 and is where this frame is sitting.
  uint64_t elr;
  uint64_t spsr;
  uint64_t sp;
} Packed(8);

// stp/ldp of a q register pair faults on a misaligned address. The vector entry aligns the stack
// pointer to 16 before anything is stored through it, so this offset is the whole of what the frame
// layout has to guarantee.
static_assert(offsetof(TrapFrame, fpu) % 16 == 0);
static_assert(sizeof(TrapFrame) % 16 == 0);
} // namespace desktop::kernel

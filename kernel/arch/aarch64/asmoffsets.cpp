/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Offset header generation
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/boot.h>
#include <arch/context.h>
#include <kernel/boot.h>
#include <kernel/kernel.h>
#include <kernel/process.h>

#pragma clang diagnostic ignored "-Winvalid-offsetof"

// Widened before printing, because the operand is emitted with its type's signedness: a uint8_t
// constant of 0xd0 would otherwise reach the assembly as -48.
#define DEFINE(sym, val) asm volatile("\n-> " #sym " %0 " #val : : "i"(uint64_t{val}))

#define BLANK() asm volatile("\n->" : :)

#define OFFSET(sym, str, mem) DEFINE(sym, offsetof(str, mem));

#define SIZE(sym, str) DEFINE(sym, sizeof(str));

void desktop::kernel::asmoffsets() {
  // In each ENTRY below, the first argument is the generated assembly symbol and the second the
  // C++ member. The symbols are referenced from .S files and must not change.

  // ProcessorControlBlock
#define ENTRY(sym, mem) OFFSET(Pcb##sym, desktop::kernel::ProcessorControlBlock, mem)
  ENTRY(CurrentThread, currentThread);
  ENTRY(Irql, irql);
  ENTRY(DeferredDispatch, deferredDispatch);
#undef ENTRY

  // ApStartupData, which a secondary processor reads before it has a stack to call anything from.
#define ENTRY(sym, mem) OFFSET(Ap##sym, desktop::kernel::boot::ApStartupData, mem)
  ENTRY(Stack, stack);
  ENTRY(KernelRoot, kernelRoot);
  ENTRY(VirtualOffset, virtualOffset);
#undef ENTRY

  // Thread
  OFFSET(ThContext, desktop::kernel::Thread, context_);
  OFFSET(ThFunction, desktop::kernel::Thread, function_);
  OFFSET(ThKernelStackPointer, desktop::kernel::Thread, kernelStackPointer_);
  OFFSET(ThReturnCode, desktop::kernel::Thread, returnCode_);
  OFFSET(ThTerminate, desktop::kernel::Thread, terminate_);
  OFFSET(ThStop, desktop::kernel::Thread, stop_);
  OFFSET(ThUserFrame, desktop::kernel::Thread, userFrame_);
  OFFSET(ThSingleStep, desktop::kernel::Thread, singleStep_);

  // TrapFrame
  SIZE(SizeofTr, desktop::kernel::TrapFrame);

  // The general-purpose registers are one array, so assembly indexes the base by 8 * n, which suits
  // ldp/stp pairs.
  OFFSET(TrX, desktop::kernel::TrapFrame, x);

#define ENTRY(sym, mem) OFFSET(Tr##sym, desktop::kernel::TrapFrame, mem)
  ENTRY(Fpu, fpu);
  ENTRY(Q, fpu.q);
  ENTRY(Fpsr, fpu.fpsr);
  ENTRY(Fpcr, fpu.fpcr);
  ENTRY(ErrorCode, errorCode);
  ENTRY(PreviousIrql, previousIrql);
  ENTRY(FaultAddress, faultAddress);
  ENTRY(Elr, elr);
  ENTRY(Spsr, spsr);
  ENTRY(Sp, sp);
#undef ENTRY
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// Widened before it is printed, because the operand is emitted with the sign of the type it came
// from: a uint8_t constant of 0xd0 would otherwise reach the assembly as -48.
#define DEFINE(sym, val) asm volatile("\n-> " #sym " %0 " #val : : "i"(uint64_t{val}))

#define BLANK() asm volatile("\n->" : :)

#define OFFSET(sym, str, mem) DEFINE(sym, offsetof(str, mem));

#define SIZE(sym, str) DEFINE(sym, sizeof(str));

void desktop::kernel::asmoffsets() {
  // NvContext
  //
// The first argument names the generated assembly symbol and the second
// names the C++ member. The symbols are referenced from .S files and must
// not move.
#define ENTRY(sym, mem) OFFSET(Nv##sym, desktop::kernel::NvContext, mem)
  ENTRY(X19, x19);
  ENTRY(X20, x20);
  ENTRY(X21, x21);
  ENTRY(X22, x22);
  ENTRY(X23, x23);
  ENTRY(X24, x24);
  ENTRY(X25, x25);
  ENTRY(X26, x26);
  ENTRY(X27, x27);
  ENTRY(X28, x28);
  ENTRY(Fp, fp);
  ENTRY(Lr, lr);
  ENTRY(Sp, sp);
#undef ENTRY

  // ProcessorControlBlock
#define ENTRY(sym, mem) OFFSET(Pcb##sym, desktop::kernel::ProcessorControlBlock, mem)
  ENTRY(CurrentThread, currentThread);
#undef ENTRY

  // ApStartupData, which a secondary processor reads before it has a stack to call anything from.
#define ENTRY(sym, mem) OFFSET(Ap##sym, desktop::kernel::boot::ApStartupData, mem)
  ENTRY(Stack, stack);
  ENTRY(KernelRoot, kernelRoot);
#undef ENTRY

  // Thread
  OFFSET(ThContext, desktop::kernel::Thread, context_);
  OFFSET(ThFunction, desktop::kernel::Thread, function_);
  OFFSET(ThKernelStackPointer, desktop::kernel::Thread, kernelStackPointer_);
  OFFSET(ThNvContext, desktop::kernel::Thread, nvContext_);
  OFFSET(ThReturnCode, desktop::kernel::Thread, returnCode_);
  OFFSET(ThTerminate, desktop::kernel::Thread, terminate_);

  // TrapFrame
  SIZE(SizeofTr, desktop::kernel::TrapFrame);

  // The general purpose registers are one array rather than 31 members, so the assembly indexes
  // this base by 8 * n instead of naming each one. That is what an ldp/stp pair wants anyway.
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

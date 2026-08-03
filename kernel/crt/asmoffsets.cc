/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Offset header generation
 *   Desktop Kernel Core Component
 **********************************************************/
#include <desktop/kernel.h>
#include <internal/boot.h>
#include <internal/kernel.h>

#pragma clang diagnostic ignored "-Winvalid-offsetof"

#define DEFINE(sym, val) asm volatile("\n-> " #sym " %0 " #val : : "i"(val))

#define BLANK() asm volatile("\n->" : :)

#define OFFSET(sym, str, mem) DEFINE(sym, offsetof(str, mem));

#define SIZE(sym, str) DEFINE(sym, sizeof(str));

void desktop::kernel::asmoffsets() {
  //
  // ApStartupData
  //
// The first argument names the generated assembly symbol and the second
// names the C++ member. They were one token until the members were
// renamed; the symbols are referenced from .S files and must not move.
#define ENTRY(sym, mem) OFFSET(Sap##sym, desktop::kernel::boot::ApStartupData, mem)
  ENTRY(Gdt, gdt);
  ENTRY(Gdtr, gdtr);
  ENTRY(InitializeProcessor, initializeProcessor);
  ENTRY(PageDirectory, pageDirectory);
#undef ENTRY

  //
  // NvContext
  //
// The first argument names the generated assembly symbol and the second
// names the C++ member. They were one token until the members were
// renamed; the symbols are referenced from .S files and must not move.
#define ENTRY(sym, mem) OFFSET(Nv##sym, desktop::kernel::NvContext, mem)
  ENTRY(Rbx, rbx);
  ENTRY(Rbp, rbp);
  ENTRY(R12, r12);
  ENTRY(R13, r13);
  ENTRY(R14, r14);
  ENTRY(R15, r15);
#undef ENTRY

  //
  // ProcessorControlBlock
  //
// The first argument names the generated assembly symbol and the second
// names the C++ member. They were one token until the members were
// renamed; the symbols are referenced from .S files and must not move.
#define ENTRY(sym, mem) OFFSET(Pcb##sym, desktop::kernel::ProcessorControlBlock, mem)
  ENTRY(CurrentThread, currentThread);
#undef ENTRY

  //
  // Thread
  //
  OFFSET(ThContext, desktop::kernel::Thread, context_);
  OFFSET(ThFunction, desktop::kernel::Thread, function_);
  OFFSET(ThKernelStackPointer, desktop::kernel::Thread, kernelStackPointer_);
  OFFSET(ThNvContext, desktop::kernel::Thread, nvContext_);
  OFFSET(ThReturnCode, desktop::kernel::Thread, returnCode_);
  OFFSET(ThState, desktop::kernel::Thread, state_);

  //
  // TrapFrame
  //
  SIZE(SizeofTr, desktop::kernel::TrapFrame);
// The first argument names the generated assembly symbol and the second
// names the C++ member. They were one token until the members were
// renamed; the symbols are referenced from .S files and must not move.
#define ENTRY(sym, mem) OFFSET(Tr##sym, desktop::kernel::TrapFrame, mem)
  ENTRY(Rax, rax);
  ENTRY(Rcx, rcx);
  ENTRY(Rdx, rdx);
  ENTRY(Rsi, rsi);
  ENTRY(Rdi, rdi);
  ENTRY(R8, r8);
  ENTRY(R9, r9);
  ENTRY(R10, r10);
  ENTRY(R11, r11);
  ENTRY(Xmm0, xmm0);
  ENTRY(Xmm1, xmm1);
  ENTRY(Xmm2, xmm2);
  ENTRY(Xmm3, xmm3);
  ENTRY(Xmm4, xmm4);
  ENTRY(Xmm5, xmm5);
  ENTRY(Xmm6, xmm6);
  ENTRY(Xmm7, xmm7);
  ENTRY(Xmm8, xmm8);
  ENTRY(Xmm9, xmm9);
  ENTRY(Xmm10, xmm10);
  ENTRY(Xmm11, xmm11);
  ENTRY(Xmm12, xmm12);
  ENTRY(Xmm13, xmm13);
  ENTRY(Xmm14, xmm14);
  ENTRY(Xmm15, xmm15);
  ENTRY(PreviousIrql, previousIrql);
  ENTRY(Rip, rip);
  ENTRY(Cs, cs);
  ENTRY(Rsp, rsp);
  ENTRY(Ss, ss);
#undef ENTRY
}

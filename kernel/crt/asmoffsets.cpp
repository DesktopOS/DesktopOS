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

  // ProcessorControlBlock
  //
// The first argument names the generated assembly symbol and the second
// names the C++ member. They were one token until the members were
// renamed; the symbols are referenced from .S files and must not move.
#define ENTRY(sym, mem) OFFSET(Pcb##sym, desktop::kernel::ProcessorControlBlock, mem)
  ENTRY(CurrentThread, currentThread);
#undef ENTRY

  // Thread
  OFFSET(ThContext, desktop::kernel::Thread, context_);
  OFFSET(ThFunction, desktop::kernel::Thread, function_);
  OFFSET(ThKernelStackPointer, desktop::kernel::Thread, kernelStackPointer_);
  OFFSET(ThNvContext, desktop::kernel::Thread, nvContext_);
  OFFSET(ThReturnCode, desktop::kernel::Thread, returnCode_);
  OFFSET(ThState, desktop::kernel::Thread, state_);
  OFFSET(ThTerminate, desktop::kernel::Thread, terminate_);

  // The states the scheduler stub and the trap return compare against. Emitted from the enumeration
  // rather than written into the assembly by hand, so that reordering it cannot leave the two
  // disagreeing about a number that decides whether a thread is ever run again.
#define STATE(sym) DEFINE(ThState##sym, static_cast<int>(desktop::kernel::Thread::State::k##sym))
  STATE(WaitCommitted);
  STATE(Waiting);
  STATE(Terminating);
  STATE(Terminated);
#undef STATE

  // TrapFrame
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
  ENTRY(Fpu, fpu);

  // Where fxsave64 places xmm0 within the image it writes at TrFpu. Nothing stores through this;
  // it is what the unwind annotations point the debugger at.
  ENTRY(Xmm, fpu.xmm);
  ENTRY(PreviousIrql, previousIrql);
  ENTRY(Rip, rip);
  ENTRY(Cs, cs);
  ENTRY(Rsp, rsp);
  ENTRY(Ss, ss);
#undef ENTRY
}

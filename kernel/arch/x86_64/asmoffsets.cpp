/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Offset header generation
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/boot.h>
#include <arch/context.h>
#include <arch/descriptor.h>
#include <kernel/boot.h>
#include <kernel/kernel.h>

#pragma clang diagnostic ignored "-Winvalid-offsetof"

// Widened before it is printed, because the operand is emitted with the sign of the type it came
// from: a uint8_t vector of 0xd0 would otherwise reach the assembly as -48.
#define DEFINE(sym, val) asm volatile("\n-> " #sym " %0 " #val : : "i"(uint64_t{val}))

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
  ENTRY(KernelStack, kernelStack);
  ENTRY(UserStack, userStack);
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

  // Where xsave64 places xmm0 within the image it writes at TrFpu. Nothing stores through this;
  // it is what the unwind annotations point the debugger at.
  ENTRY(Xmm, fpu.xmm);
  ENTRY(ErrorCode, errorCode);
  ENTRY(PreviousIrql, previousIrql);
  ENTRY(Rip, rip);
  ENTRY(Cs, cs);
  ENTRY(Rflags, rflags);
  ENTRY(Rsp, rsp);
  ENTRY(Ss, ss);
#undef ENTRY

  // The selectors the system call entry stub writes into the frame it builds. They are the ones
  // sysretq will put back, so the definition they come from is arch/descriptor.h's rather than a
  // second spelling in the assembly.
  DEFINE(SelUserCode, desktop::kernel::kUserCodeSelector);
  DEFINE(SelUserData, desktop::kernel::kUserDataSelector);

  // The vectors the entry stubs in kernel.S are built for. Each stub raises the interrupt level to
  // its own vector's and hands the vector to the handler, so the numbers have to be the ones
  // arch/apic.h programs the controllers with rather than a second spelling beside them.
  DEFINE(VecDpc, desktop::kernel::kDpcVector);
  DEFINE(VecIrq0, desktop::kernel::kIrq0Vector);
  DEFINE(VecTimer, desktop::kernel::kTimerVector);
  DEFINE(VecIpi, desktop::kernel::kIpiVector);

  // How many interrupt line stubs kernel.S generates.
  DEFINE(CountInterruptLines, desktop::kernel::kInterruptLineCount);
}

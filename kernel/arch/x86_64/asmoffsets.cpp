/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Offset header generation
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/boot.h>
#include <arch/context.h>
#include <arch/descriptor.h>
#include <arch/svm.h>
#include <arch/vmx.h>
#include <kernel/boot.h>
#include <kernel/kernel.h>

#pragma clang diagnostic ignored "-Winvalid-offsetof"

// Widened before printing, because the operand is emitted with its type's signedness: a uint8_t
// vector of 0xd0 would otherwise reach the assembly as -48.
#define DEFINE(sym, val) asm volatile("\n-> " #sym " %0 " #val : : "i"(uint64_t{val}))

#define BLANK() asm volatile("\n->" : :)

#define OFFSET(sym, str, mem) DEFINE(sym, offsetof(str, mem));

#define SIZE(sym, str) DEFINE(sym, sizeof(str));

void desktop::kernel::asmoffsets() {
  // In each ENTRY below, the first argument is the generated assembly symbol and the second the
  // C++ member. The symbols are referenced from .S files and must not change.

  // ApStartupData
#define ENTRY(sym, mem) OFFSET(Sap##sym, desktop::kernel::boot::ApStartupData, mem)
  ENTRY(Gdt, gdt);
  ENTRY(Gdtr, gdtr);
  ENTRY(InitializeProcessor, initializeProcessor);
  ENTRY(PageDirectory, pageDirectory);
  ENTRY(Stack, stack);
#undef ENTRY

  // ProcessorControlBlock
#define ENTRY(sym, mem) OFFSET(Pcb##sym, desktop::kernel::ProcessorControlBlock, mem)
  ENTRY(CurrentThread, currentThread);
  ENTRY(Irql, irql);
  ENTRY(DeferredDispatch, deferredDispatch);
  ENTRY(KernelStack, kernelStack);
  ENTRY(UserStack, userStack);
#undef ENTRY

  // Thread
  OFFSET(ThContext, desktop::kernel::Thread, context_);
  OFFSET(ThFunction, desktop::kernel::Thread, function_);
  OFFSET(ThKernelStackPointer, desktop::kernel::Thread, kernelStackPointer_);
  OFFSET(ThReturnCode, desktop::kernel::Thread, returnCode_);
  OFFSET(ThTerminate, desktop::kernel::Thread, terminate_);
  OFFSET(ThStop, desktop::kernel::Thread, stop_);
  OFFSET(ThUserFrame, desktop::kernel::Thread, userFrame_);
  OFFSET(ThFullReturn, desktop::kernel::Thread, fullReturn_);

  // TrapFrame
  SIZE(SizeofTr, desktop::kernel::TrapFrame);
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
  ENTRY(Rbx, rbx);
  ENTRY(Rbp, rbp);
  ENTRY(R12, r12);
  ENTRY(R13, r13);
  ENTRY(R14, r14);
  ENTRY(R15, r15);
  ENTRY(Fpu, fpu);

  // Where xsave64 stores xmm0 within the image at TrFpu. Nothing stores through this; the unwind
  // annotations use it to point the debugger at the registers.
  ENTRY(Xmm, fpu.xmm);
  ENTRY(ErrorCode, errorCode);
  ENTRY(PreviousIrql, previousIrql);
  ENTRY(Rip, rip);
  ENTRY(Cs, cs);
  ENTRY(Rflags, rflags);
  ENTRY(Rsp, rsp);
  ENTRY(Ss, ss);
#undef ENTRY

  // SvmSwitch
#define ENTRY(sym, mem) OFFSET(Sw##sym, desktop::kernel::SvmSwitch, mem)
  ENTRY(Guest, guest);
  ENTRY(Host, host);
  ENTRY(Vectors, vectors);
  ENTRY(Xcr0, xcr0);
  ENTRY(Rbx, registers.rbx);
  ENTRY(Rcx, registers.rcx);
  ENTRY(Rdx, registers.rdx);
  ENTRY(Rsi, registers.rsi);
  ENTRY(Rdi, registers.rdi);
  ENTRY(Rbp, registers.rbp);
  ENTRY(R8, registers.r8);
  ENTRY(R9, registers.r9);
  ENTRY(R10, registers.r10);
  ENTRY(R11, registers.r11);
  ENTRY(R12, registers.r12);
  ENTRY(R13, registers.r13);
  ENTRY(R14, registers.r14);
  ENTRY(R15, registers.r15);
#undef ENTRY

  // VmxSwitch
#define ENTRY(sym, mem) OFFSET(Vx##sym, desktop::kernel::VmxSwitch, mem)
  ENTRY(Launched, launched);
  ENTRY(Vectors, vectors);
  ENTRY(Xcr0, xcr0);
  ENTRY(Cr2, cr2);
  ENTRY(Rax, registers.rax);
  ENTRY(Rbx, registers.rbx);
  ENTRY(Rcx, registers.rcx);
  ENTRY(Rdx, registers.rdx);
  ENTRY(Rsi, registers.rsi);
  ENTRY(Rdi, registers.rdi);
  ENTRY(Rbp, registers.rbp);
  ENTRY(R8, registers.r8);
  ENTRY(R9, registers.r9);
  ENTRY(R10, registers.r10);
  ENTRY(R11, registers.r11);
  ENTRY(R12, registers.r12);
  ENTRY(R13, registers.r13);
  ENTRY(R14, registers.r14);
  ENTRY(R15, registers.r15);
#undef ENTRY
  DEFINE(VmxHostRsp, desktop::kernel::Vmx::kHostRsp);
  DEFINE(InitialMxcsr, desktop::kernel::kInitialMxcsr);

  // Selectors the system call entry stub writes into its frame, which sysretq restores. Taken from
  // arch/descriptor.h rather than spelled again in assembly.
  DEFINE(SelUserCode, desktop::kernel::kUserCodeSelector);
  DEFINE(SelUserData, desktop::kernel::kUserDataSelector);

  // Vectors the kernel.S entry stubs are built for. Each stub raises the level to its vector's and
  // passes the vector to the handler, so these must be the values arch/apic.h programs the
  // controllers with.
  DEFINE(VecDpc, desktop::kernel::kDpcVector);
  DEFINE(VecIrq0, desktop::kernel::kIrq0Vector);
  DEFINE(VecTimer, desktop::kernel::kTimerVector);
  DEFINE(VecIpi, desktop::kernel::kIpiVector);
  DEFINE(VecSleep, desktop::kernel::kSleepVector);
  DEFINE(DeferredDpc, desktop::kernel::kDeferredDpc);
  DEFINE(DeferredScheduler, desktop::kernel::kDeferredScheduler);

  // Number of interrupt line stubs kernel.S generates.
  DEFINE(CountInterruptLines, desktop::kernel::kInterruptLineCount);
}

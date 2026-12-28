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
#include <arch/hyp.h>
#include <arch/pte.h>
#include <bit>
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

  // A 2 MB block of the boot tables, less the physical address, which start.S adds. Writable and
  // executable: the kernel's own tables, which replace these, give each segment its permissions.
  DEFINE(BootBlock, std::bit_cast<uint64_t>(
                        Pte::mediumPage(0, MemoryPermissions::kReadWriteExecute).global(true)));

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

  // FpuState, for hyp.S, which saves it apart from a trap frame.
  OFFSET(FpuFpsr, desktop::kernel::FpuState, fpsr);
  OFFSET(FpuFpcr, desktop::kernel::FpuState, fpcr);

  // HypSystemRegisters: hyp.S takes the registers in their declared order, and only the keys by
  // name.
  OFFSET(SysKeys, desktop::kernel::HypSystemRegisters, keys);

  // HypProcessor
#define ENTRY(sym, mem) OFFSET(Hp##sym, desktop::kernel::HypProcessor, mem)
  ENTRY(Guest, guest);
  ENTRY(Lists, lists);
  ENTRY(PriorityRegisters, priorityRegisters);
  ENTRY(Keys, keys);
  ENTRY(Hcr, hcr);
  ENTRY(Mdcr, mdcr);
  ENTRY(Cnthctl, cnthctl);
  ENTRY(Affinity, affinity);
  ENTRY(X, x);
  ENTRY(Elr, elr);
  ENTRY(System, system);
  ENTRY(Fpu, fpu);
  ENTRY(Pages, pages);
#undef ENTRY

  // HypGuest
#define ENTRY(sym, mem) OFFSET(Hg##sym, desktop::kernel::HypGuest, mem)
  ENTRY(X, x);
  ENTRY(Pc, pc);
  ENTRY(Hcr, hcr);
  ENTRY(Mdcr, mdcr);
  ENTRY(Cnthctl, cnthctl);
  ENTRY(Affinity, affinity);
  ENTRY(Flush, flush);
  ENTRY(TimerControl, timerControl);
  ENTRY(System, system);
  ENTRY(Control, interface.control);
  ENTRY(Machine, interface.machine);
  ENTRY(Lists, interface.lists);
  ENTRY(ActivePriorities, interface.activePriorities);
  ENTRY(Maintenance, interface.maintenance);
  ENTRY(Empty, interface.empty);
  ENTRY(Ended, interface.ended);
  ENTRY(Syndrome, syndrome);
  ENTRY(FaultAddress, faultAddress);
  ENTRY(FaultPage, faultPage);
  ENTRY(Fpu, fpu);
#undef ENTRY
}

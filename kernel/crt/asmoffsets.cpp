/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Offset header generation
 *   Desktop Kernel Core Component
 **********************************************************/
#include <internal/boot.h>
#include <internal/kernel.h>
#include <muon/kernel.h>

#pragma clang diagnostic ignored "-Winvalid-offsetof"

#define DEFINE(sym, val) \
    asm volatile("\n-> " #sym " %0 " #val : : "i"(val))

#define BLANK() asm volatile("\n->" : :)

#define OFFSET(sym, str, mem) \
    DEFINE(sym, offsetof(str, mem));

#define SIZE(sym, str) \
    DEFINE(sym, sizeof(str));

void Desktop::Kernel::asmoffsets()
{
    //
    // ApStartupData
    //
#define ENTRY(entry) OFFSET(Sap##entry, Desktop::Kernel::Boot::ApStartupData, entry)
    ENTRY(Gdt);
    ENTRY(Gdtr);
    ENTRY(InitializeProcessor);
    ENTRY(PageDirectory);
#undef ENTRY

    //
    // NvContext
    //
#define ENTRY(entry) OFFSET(Nv##entry, Desktop::Kernel::NvContext, entry)
    ENTRY(Rbx);
    ENTRY(Rbp);
    ENTRY(R12);
    ENTRY(R13);
    ENTRY(R14);
    ENTRY(R15);
#undef ENTRY

    //
    // ProcessorControlBlock
    //
#define ENTRY(entry) OFFSET(Pcb##entry, Desktop::Kernel::ProcessorControlBlock, entry)
    ENTRY(CurrentThread);
#undef ENTRY

    //
    // Thread
    //
    OFFSET(ThContext, Desktop::Kernel::Thread, m_context);
    OFFSET(ThFunction, Desktop::Kernel::Thread, m_function);
    OFFSET(ThKernelStackPointer, Desktop::Kernel::Thread, m_kernelStackPointer);
    OFFSET(ThNvContext, Desktop::Kernel::Thread, m_nvContext);
    OFFSET(ThReturnCode, Desktop::Kernel::Thread, m_returnCode);
    OFFSET(ThState, Desktop::Kernel::Thread, m_state);

    //
    // TrapFrame
    //
    SIZE(SizeofTr, Desktop::Kernel::TrapFrame);
#define ENTRY(entry) OFFSET(Tr##entry, Desktop::Kernel::TrapFrame, entry)
    ENTRY(Rax);
    ENTRY(Rcx);
    ENTRY(Rdx);
    ENTRY(Rsi);
    ENTRY(Rdi);
    ENTRY(R8);
    ENTRY(R9);
    ENTRY(R10);
    ENTRY(R11);
    ENTRY(Xmm0);
    ENTRY(Xmm1);
    ENTRY(Xmm2);
    ENTRY(Xmm3);
    ENTRY(Xmm4);
    ENTRY(Xmm5);
    ENTRY(Xmm6);
    ENTRY(Xmm7);
    ENTRY(Xmm8);
    ENTRY(Xmm9);
    ENTRY(Xmm10);
    ENTRY(Xmm11);
    ENTRY(Xmm12);
    ENTRY(Xmm13);
    ENTRY(Xmm14);
    ENTRY(Xmm15);
    ENTRY(PreviousIrql);
    ENTRY(Rip);
    ENTRY(Rsp);
#undef ENTRY
}

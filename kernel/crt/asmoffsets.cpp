/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Offset header generation
*   Muon Kernel Core Component
**********************************************************/
#include <internal/boot.h>
#include <internal/kernel.h>
#include <muon/kernel.h>

#pragma clang diagnostic ignored "-Winvalid-offsetof"

#define DEFINE(sym, val) \
    asm volatile("\n-> " #sym " %0 " #val : : "i" (val))

#define BLANK() asm volatile("\n->" : : )

#define OFFSET(sym, str, mem) \
    DEFINE(sym, offsetof(str, mem));

#define SIZE(sym, str) \
    DEFINE(sym, sizeof(str));

void Muon::Kernel::asmoffsets()
{
    //
    // ApStartupData
    //
#define ENTRY(entry) OFFSET(Sap ## entry, Muon::Kernel::Boot::ApStartupData, entry)
    ENTRY(Gdt);
    ENTRY(Gdtr);
    ENTRY(InitializeProcessor);
    ENTRY(PageDirectory);
#undef ENTRY

    //
    // NvContext
    //
#define ENTRY(entry) OFFSET(Nv ## entry, Muon::Kernel::NvContext, entry)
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
#define ENTRY(entry) OFFSET(Pcb ## entry, Muon::Kernel::ProcessorControlBlock, entry)
    ENTRY(CurrentThread);
#undef ENTRY

    //
    // Thread
    //
    OFFSET(ThContext, Muon::Kernel::Thread, m_context);
    OFFSET(ThFunction, Muon::Kernel::Thread, m_function);
    OFFSET(ThKernelStackPointer, Muon::Kernel::Thread, m_kernelStackPointer);
    OFFSET(ThNvContext, Muon::Kernel::Thread, m_nvContext);
    OFFSET(ThReturnCode, Muon::Kernel::Thread, m_returnCode);
    OFFSET(ThState, Muon::Kernel::Thread, m_state);

    //
    // TrapFrame
    //
    SIZE(SizeofTr, Muon::Kernel::TrapFrame);
#define ENTRY(entry) OFFSET(Tr ## entry, Muon::Kernel::TrapFrame, entry)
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

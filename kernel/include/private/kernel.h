/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Core kernel support (private)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstdint>
#include <cstring>
#include <exception>
#include <new>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    struct TrapFrame;
    typedef void (*InterruptHandler)(TrapFrame *frame);


    class IdtEntry
    {
    public:
        enum class Type
        {
            Interrupt,
            Trap
        };

        IdtEntry();
        IdtEntry(enum Type type, InterruptHandler handler, int ist = 0);
        void Update(const IdtEntry &entry);

    private:
        uint32_t offset : 16;
        uint32_t segment : 16;
        uint32_t ist : 3;
        uint32_t reserved : 5;
        uint32_t type : 4;
        uint32_t reserved2: 1;
        uint32_t dpl : 2;
        uint32_t p : 1;
        uint32_t offset2 : 16;
        uint32_t offset3;
        uint32_t reserved3;
    } Packed(4);


    struct TrapFrame
    {
        uint64_t Rax;
        uint64_t Rcx;
        uint64_t Rdx;
        uint64_t Rsi;
        uint64_t Rdi;
        uint64_t R8;
        uint64_t R9;
        uint64_t R10;
        uint64_t R11;
        uint64_t Unused;
        uint128_t Xmm0;
        uint128_t Xmm1;
        uint128_t Xmm2;
        uint128_t Xmm3;
        uint128_t Xmm4;
        uint128_t Xmm5;
        uint128_t Xmm6;
        uint128_t Xmm7;
        uint128_t Xmm8;
        uint128_t Xmm9;
        uint128_t Xmm10;
        uint128_t Xmm11;
        uint128_t Xmm12;
        uint128_t Xmm13;
        uint128_t Xmm14;
        uint128_t Xmm15;
        uint64_t Unused2;
        uint64_t Rip;
    } Packed(8);


    void AlignmentCheckHandler(TrapFrame *frame);
    void BoundRangeExceededHandler(TrapFrame *frame);
    void BreakpointHandler(TrapFrame *frame);
    void CoprocessorSegmentOverrunHandler(TrapFrame *frame);
    void DebugHandler(TrapFrame *frame);
    void DeviceNotAvailableHandler(TrapFrame *frame);
    void DivideErrorHandler(TrapFrame *frame);
    void DoubleFaultHandler(TrapFrame *frame);
    void GeneralProtectionHandler(TrapFrame *frame);
    void InvalidOpcodeHandler(TrapFrame *frame);
    void InvalidTssHandler(TrapFrame *frame);
    void MachineCheckHandler(TrapFrame *frame);
    void NmiHandler(TrapFrame *frame);
    void OverflowHandler(TrapFrame *frame);
    void PageFaultHandler(TrapFrame *frame);
    void SegmentNotPresentHandler(TrapFrame *frame);
    void SimdFloatingPointHandler(TrapFrame *frame);
    void StackFaultHandler(TrapFrame *frame);
    void TerminateHandler();
    void VirtualizationHandler(TrapFrame *frame);
    void X87FpuFloatingPointHandler(TrapFrame *frame);


    extern uint64_t GdtBsp[4] Aligned(16);
    extern IdtEntry Idt[256] Aligned(8);
}

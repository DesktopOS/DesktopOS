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
        uint64_t rax;
        uint64_t rcx;
        uint64_t rdx;
        uint64_t rsi;
        uint64_t rdi;
        uint64_t r8;
        uint64_t r9;
        uint64_t r10;
        uint64_t r11;
        uint64_t unused;
        uint128_t xmm0;
        uint128_t xmm1;
        uint128_t xmm2;
        uint128_t xmm3;
        uint128_t xmm4;
        uint128_t xmm5;
        uint128_t xmm6;
        uint128_t xmm7;
        uint128_t xmm8;
        uint128_t xmm9;
        uint128_t xmm10;
        uint128_t xmm11;
        uint128_t xmm12;
        uint128_t xmm13;
        uint128_t xmm14;
        uint128_t xmm15;
        uint64_t rip;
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

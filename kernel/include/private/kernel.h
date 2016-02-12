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
#include <time.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    struct TrapFrame;
    typedef void (*InterruptHandler)();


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


    void AlignmentCheckException();
    void AlignmentCheckHandler(TrapFrame *frame);
    void BoundRangeExceededException();
    void BoundRangeExceededHandler(TrapFrame *frame);
    void BreakpointException();
    void BreakpointHandler(TrapFrame *frame);
    void DebugException();
    void DebugHandler(TrapFrame *frame);
    void DeviceNotAvailableException();
    void DeviceNotAvailableHandler(TrapFrame *frame);
    void DivideErrorException();
    void DoubleFaultException();
    void DoubleFaultHandler(TrapFrame *frame);
    void GeneralProtectionException();
    void GeneralProtectionHandler(TrapFrame *frame);
    void InvalidOpcodeException();
    void InvalidOpcodeHandler(TrapFrame *frame);
    void InvalidTssException();
    void InvalidTssHandler(TrapFrame *frame);
    void MachineCheckException();
    void MachineCheckHandler(TrapFrame *frame);
    void NmiHandler(TrapFrame *frame);
    void NmiInterrupt();
    void OverflowException();
    void OverflowHandler(TrapFrame *frame);
    void PageFaultException();
    void SegmentNotPresent();
    void SegmentNotPresentHandler(TrapFrame *frame);
    void SimdFloatingPointException();
    void SimdFloatingPointHandler(TrapFrame *frame);
    void StackFaultException();
    void StackFaultHandler(TrapFrame *frame);
    void TerminateHandler();
    void VirtualizationException();
    void VirtualizationHandler(TrapFrame *frame);
    void X87FpuFloatingPointError();
    void X87FpuFloatingPointHandler(TrapFrame *frame);


    extern uint64_t GdtBsp[4] Aligned(16);
    extern IdtEntry Idt[256] Aligned(8);
}

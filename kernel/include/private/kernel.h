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
#include <emmintrin.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/io.h>
#include <muon/runtime.h>
#include <muon/types.h>
#define UNW_LOCAL_ONLY
#include <libunwind.h>


namespace Muon::Kernel
{
    struct TrapFrame;
    typedef void (*InterruptHandler)();


    enum class ApicRegister
    {
        SpuriousInterruptVector = 0xf0,
        IcrLow = 0x300,
        IcrHigh = 0x310,
        LvtTimer = 0x320,
        InitialCount = 0x380,
        CurrentCount = 0x390,
        DivideConfiguration = 0x3e0
    };


    enum class IcrMode
    {
        Self = 1,
        All = 2,
        AllExcludingSelf = 3
    };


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

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-private-field"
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
#pragma clang diagnostic pop

    void Exception00();
    void Exception01();
    void Exception02();
    void Exception03();
    void Exception04();
    void Exception05();
    void Exception06();
    void Exception07();
    void Exception08();
    void Exception0a();
    void Exception0b();
    void Exception0c();
    void Exception0d();
    void Exception0e();
    void Exception11();
    void Exception12();
    void Interrupt20();
    void Interruptd0();
    void InvalidTssException();
    void MachineCheckException();
    uint32_t ReadApicRegister(ApicRegister reg);
    uint64_t ReadMsr(uint32_t reg);
    void SchedulerInterrupt();
    void SegmentNotPresent();
    void SetApicTimer(unsigned timeMs);
    void SimdFloatingPointException();
    void SpuriousInterrupt();
    void TerminateHandler();
    void VirtualizationException();
    void WriteApicRegister(ApicRegister reg, uint32_t value);
    void WriteIcr(IcrMode mode, uint8_t vector);
    void WriteMsr(uint32_t reg, uint64_t value);
    void X87FpuFloatingPointError();


    extern volatile uint32_t *ApicBase;
    extern uint32_t GdtBsp[8] Aligned(16);
    extern IdtEntry Idt[256] Aligned(8);
    extern uint32_t OneMs;
}

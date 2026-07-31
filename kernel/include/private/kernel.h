/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Core kernel support (private)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <exception>
#include <new>
#include <queue>
#include <set>
#include <time.h>
#include <emmintrin.h>
#include <x86intrin.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <internal/boot.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/io.h>
#include <muon/runtime.h>
#include <muon/types.h>
#define UNW_LOCAL_ONLY
#include <libunwind.h>
extern "C"
{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "acpi/acpi.h"
#pragma clang diagnostic pop
}

namespace Desktop::Kernel
{
    struct TrapFrame;
    typedef void (*InterruptHandler)();

    enum class ApicDeliveryMode
    {
        Fixed = 0,
        LowestPriority = 1,
        Smi = 2,
        Nmi = 4,
        Init = 5,
        ExtInt = 6,
        StartUp = 6
    };

    enum class ApicRegister
    {
        LocalApicId = 0x20,
        SpuriousInterruptVector = 0xf0,
        IcrLow = 0x300,
        IcrHigh = 0x310,
        LvtTimer = 0x320,
        InitialCount = 0x380,
        CurrentCount = 0x390,
        DivideConfiguration = 0x3e0
    };

    enum class IrqTriggerMode
    {
        Edge = 0,
        Level = 1
    };

    void UnexpectedTrap();

    class IdtEntry
    {
    public:
        enum class Type
        {
            Interrupt,
            Trap
        };

        IdtEntry(enum Type type = Type::Interrupt,
                 InterruptHandler handler = UnexpectedTrap,
                 int dpl = 0,
                 int ist = 0);

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-private-field"
    private:
        uint32_t offset : 16;
        uint32_t segment : 16;
        uint32_t ist : 3;
        uint32_t reserved : 5;
        uint32_t type : 4;
        uint32_t reserved2 : 1;
        uint32_t dpl : 2;
        uint32_t p : 1;
        uint32_t offset2 : 16;
        uint32_t offset3;
        uint32_t reserved3;
    } Packed(4);
#pragma clang diagnostic pop

    struct Interrupt : public boost::intrusive::slist_base_hook<>
    {
        void *Context;
        IsrFunction Isr;
    };

    struct IoApic
    {
        volatile uint32_t *Address;
        uint_fast32_t IrqBase;
    };

    struct Tss
    {
        uint32_t Reserved;
        void *Rsp0;
        uint64_t Rsp1;
        uint64_t Rsp2;
        uint64_t Reserved2;
        void *Ist1;
        void *Ist2;
        void *Ist3;
        void *Ist4;
        void *Ist5;
        void *Ist6;
        void *Ist7;
        uint64_t Reserved3;
        uint16_t Reserved4;
        uint16_t IoMapAddress;
    } Packed(4);

    struct CompareTimersMax
    {
        inline constexpr bool operator()(const Timer &lhs, const Timer &rhs) const
        {
            return lhs.GetMaxExpiration() < rhs.GetMaxExpiration();
        }
    };

    struct CompareTimersMin
    {
        inline constexpr bool operator()(const Timer &lhs, const Timer &rhs) const
        {
            return lhs.GetMinExpiration() < rhs.GetMinExpiration();
        }
    };

    void Exception00();
    void Exception01();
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
    void Exception10();
    void Exception11();
    void Exception12();
    void Exception13();
    void Exception14();
    uint64_t GetRealtimeClock();
    void Interrupt20();
    void Interrupt30();
    void Interrupt31();
    void Interrupt32();
    void Interrupt33();
    void Interrupt34();
    void Interrupt35();
    void Interrupt36();
    void Interrupt37();
    void Interrupt38();
    void Interrupt39();
    void Interrupt3a();
    void Interrupt3b();
    void Interrupt3c();
    void Interrupt3d();
    void Interrupt3e();
    void Interrupt3f();
    void Interruptd0();
    void Interrupte0();
    void InvalidTssException();
    void MachineCheckException();
    void NmiInterrupt();
    uint32_t ReadApicRegister(ApicRegister reg);
    uint64_t ReadMsr(uint32_t reg);
    void SchedulerInterrupt();
    void SegmentNotPresent();
    void SendIpi(uint8_t vector,
                 uint8_t apicId = CurrentPcb()->ApicId,
                 ApicDeliveryMode mode = ApicDeliveryMode::Fixed);

    void SendIpiToAll(uint8_t vector);
    void SendNmi();
    void SetApicTimer(unsigned timeMs);
    void SimdFloatingPointException();
    void SpuriousInterrupt();
    void TerminateHandler();
    void VirtualizationException();
    void WriteApicRegister(ApicRegister reg, uint32_t value);
    void WriteIoApicIrq(int irq,
                        bool activeHigh = true,
                        IrqTriggerMode mode = IrqTriggerMode::Edge);

    void WriteMsr(uint32_t reg, uint64_t value);
    void X87FpuFloatingPointError();

    typedef boost::intrusive::multiset<Timer,
                                       boost::intrusive::base_hook<TimerMaxHook>,
                                       boost::intrusive::compare<CompareTimersMax>>
        MaxTimerQueue;

    typedef boost::intrusive::multiset<Timer,
                                       boost::intrusive::base_hook<TimerMinHook>,
                                       boost::intrusive::compare<CompareTimersMin>>
        MinTimerQueue;

    extern volatile uint32_t *ApicBase;
    extern uint32_t ApicCyclesInOneMillisecond;
    constexpr uint8_t DpcVector = 0x20;
    extern std::vector<IoApic> IoApics;
    constexpr uint8_t IpiVector = 0xe0;
    constexpr uint8_t Irq0Vector = 0x30;
    extern uint_fast32_t NumProcessors;
    extern volatile bool PanicInProgress;
    extern uint64_t RealtimeClockOffset;
    constexpr uint8_t SchedulerVector = 0x21;
    extern uint32_t GdtBsp[12] Aligned(16);
    extern IdtEntry Idt[256] Aligned(8);
    extern Spinlock IsrListLock[16];
    extern std::vector<ProcessorControlBlock *> *Processors;
    extern MaxTimerQueue TimerQueueMax;
    extern MinTimerQueue TimerQueueMin;
    extern Spinlock TimerQueueLock;
    extern uint64_t TscCyclesInOneMicrosecond;
    extern Tss TssBsp;
}

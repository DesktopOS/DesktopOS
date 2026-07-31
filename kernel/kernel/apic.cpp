/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   APIC support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace Desktop::Kernel
{

    enum class IpiShorthand
    {
        None,
        Self,
        All,
        AllExcludingSelf
    };

    volatile uint32_t *ApicBase;
    uint32_t ApicCyclesInOneMillisecond;
    static Spinlock IoApicLock(Irql::High);
    std::vector<IoApic> IoApics;

    uint32_t ReadApicRegister(ApicRegister reg)
    {
        return *AddPtr(ApicBase, static_cast<unsigned>(reg));
    }

    void SendIpi(uint8_t vector, uint8_t apicId, ApicDeliveryMode mode)
    {
        InterruptProtection::Region ipr(Irql::High);

        //
        // Wait until the ICR status is clear.
        //
        while (ReadApicRegister(ApicRegister::IcrLow) & 0x1000)
        {
            _mm_pause();
        }

        WriteApicRegister(ApicRegister::IcrHigh, static_cast<uint32_t>(apicId) << 24);
        WriteApicRegister(ApicRegister::IcrLow, (static_cast<uint32_t>(mode) << 8) | 0x4000 | vector);
    }

    void SendIpiToAll(uint8_t vector)
    {
        InterruptProtection::Region ipr(Irql::High);

        //
        // Wait until the ICR status is clear.
        //
        while (ReadApicRegister(ApicRegister::IcrLow) & 0x1000)
        {
            _mm_pause();
        }

        WriteApicRegister(ApicRegister::IcrLow,
                          (static_cast<uint32_t>(IpiShorthand::All) << 18) | 0x4000 | vector);
    }

    void SendNmi()
    {
        InterruptProtection::Region ipr(Irql::High);

        //
        // Wait until the ICR status is clear.
        //
        while (ReadApicRegister(ApicRegister::IcrLow) & 0x1000)
        {
            _mm_pause();
        }

        WriteApicRegister(ApicRegister::IcrLow,
                          (static_cast<uint32_t>(IpiShorthand::AllExcludingSelf) << 18) |
                              (static_cast<uint32_t>(ApicDeliveryMode::Nmi) << 8) |
                              0x4000);
    }

    void SetApicTimer(unsigned timeMs)
    {
        WriteApicRegister(ApicRegister::InitialCount,
                          std::max(static_cast<unsigned>(1), timeMs * ApicCyclesInOneMillisecond));
    }

    void WriteApicRegister(ApicRegister reg, uint32_t value)
    {
        *AddPtr(ApicBase, static_cast<unsigned>(reg)) = value;
    }

    void WriteIoApicIrq(int irq, bool activeHigh, IrqTriggerMode mode)
    {
        //
        // Lock IO APIC access and mask interrupts.
        //
        Lock::Region lock(IoApicLock);

        for (auto itr = IoApics.cbegin(); itr != IoApics.cend(); ++itr)
        {
            //
            // The IO APIC vector is sorted from highest base IRQ to lowest.
            //
            if (itr->IrqBase <= irq)
            {
                //
                // Program the high dword with the BSP as the destination.
                //
                *(itr->Address) = 0x11 + irq * 2;
                *(itr->Address + 4) = 0;

                //
                // Program the low dword of the IRQ register.
                //
                uint32_t value = irq + Irq0Vector +
                                 (static_cast<uint32_t>(ApicDeliveryMode::Fixed) << 8) +
                                 (static_cast<uint32_t>(mode) << 15);

                if (!activeHigh)
                {
                    value |= 1 << 13;
                }

                *(itr->Address) = 0x10 + irq * 2;
                *(itr->Address + 4) = value;

                DbgPrintf("Programming IRQ %d, active %d, trigger %d", irq, static_cast<int>(activeHigh), static_cast<int>(mode));
                return;
            }
        }

        throw InvalidOperationException();
    }
}

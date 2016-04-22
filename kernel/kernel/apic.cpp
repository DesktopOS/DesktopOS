/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   APIC support
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {

enum class IpiShorthand
{
    None,
    Self,
    All,
    AllExcludingSelf
};


volatile uint32_t *ApicBase;
uint32_t ApicCyclesInOneMillisecond;
std::vector<IoApic> IoApics;


uint32_t ReadApicRegister(ApicRegister reg)
{
    return *AddPtr(ApicBase, static_cast<unsigned>(reg));
}


void SendIpi(uint8_t vector, uint8_t apicId, IpiDeliveryMode mode)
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
                      (static_cast<uint32_t>(IpiDeliveryMode::Nmi) << 8) |
                      0x4000);
}


void SetApicTimer(unsigned timeMs)
{
    DbgPrintf("SetApicTimer %u ms", timeMs);
    WriteApicRegister(ApicRegister::InitialCount,
                      std::max(static_cast<unsigned>(1), timeMs * ApicCyclesInOneMillisecond));
}


void WriteApicRegister(ApicRegister reg, uint32_t value)
{
    *AddPtr(ApicBase, static_cast<unsigned>(reg)) = value;
}
}

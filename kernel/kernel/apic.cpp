/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   APIC support
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {

volatile uint32_t *ApicBase;
uint32_t OneMs;


uint32_t ReadApicRegister(ApicRegister reg)
{
    return *AddPtr(ApicBase, static_cast<unsigned>(reg));
}


void SetApicTimer(unsigned timeMs)
{
    WriteApicRegister(ApicRegister::InitialCount, timeMs * OneMs);
}


void WriteApicRegister(ApicRegister reg, uint32_t value)
{
    *AddPtr(ApicBase, static_cast<unsigned>(reg)) = value;
}
}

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


uint32_t ReadApicRegister(unsigned reg)
{
    return *AddPtr(ApicBase, reg);
}


void WriteApicRegister(unsigned reg, uint32_t value)
{
    *AddPtr(ApicBase, reg) = value;
}
}

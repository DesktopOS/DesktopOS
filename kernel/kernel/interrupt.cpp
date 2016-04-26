/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Interrupt support
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {

IdtEntry::IdtEntry(enum Type type, InterruptHandler handler, int dpl, int ist)
{
    memset(this, 0, sizeof(*this));

    if (type == IdtEntry::Type::Interrupt)
    {
        this->type = 0xe;
    }
    else
    {
        this->type = 0xf;
    }

    auto address = reinterpret_cast<uintptr_t>(handler);
    offset = address;
    segment = 8;
    this->dpl = dpl;
    this->ist = ist;
    p = 1;
    offset2 = address >> 16;
    offset3 = address >> 32;
}


void IsrDispatch(TrapFrame *frame, int vector)
{
    DbgPrintf("IRQ %d", vector - Irq0Vector);
}
}

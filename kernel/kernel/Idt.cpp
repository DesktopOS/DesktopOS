/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Interrupt descriptor table entry
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {

IdtEntry::IdtEntry()
{
    memset(this, 0, sizeof(*this));
}


IdtEntry::IdtEntry(enum Type type, InterruptHandler handler, int ist)
    : IdtEntry()
{
    if (type == IdtEntry::Type::Interrupt)
    {
        this->type == 0xe;
    }
    else
    {
        this->type = 0xf;
    }

    auto address = reinterpret_cast<uintptr_t>(handler);
    offset = address;
    segment = 8;
    this->ist = ist;
    p = 1;
    offset2 = address >> 16;
    offset3 = address >> 32;
}


void IdtEntry::Update(const IdtEntry &entry)
{
    DisabledInterruptsRegion dir;
    memcpy(this, &entry, sizeof(*this));
}
}

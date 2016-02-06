/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Pte class
*   Muon Kernel Core Component
**********************************************************/
#include <private/memory.h>

namespace Muon::Kernel {


Pte::Pte()
{
    //
    // Important: the default constructor must not perform any initialization, as it will be called
    // early in boot to initialize the Pte arrays that represent the top level page tables that are
    // already in use.
    //
}

Pte::Pte(enum Type type)
    : asInt(0)
{
    if (type == Type::Physical)
    {
        present = 1;
    }
}


void Pte::PhysicalAddress(physaddr_t address)
{
    assert(address % PageSize == 0);
    pfn = address / PageSize;
}


void Pte::Update(Pte pte)
{
    asInt = pte.asInt;
}


void Pte::Writeable(bool writeable)
{
    write = writeable;
}
}

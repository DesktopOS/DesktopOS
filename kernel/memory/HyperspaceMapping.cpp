/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Hyperspace mapping
*   Muon Kernel Core Component
**********************************************************/
#include <private/memory.h>

namespace Muon::Kernel {

static void *hyperspace = reinterpret_cast<void *>(0xffffff0000000000);


HyperspaceMapping::HyperspaceMapping(physaddr_t address, MemoryPermissions permissions)
{
    Pte *pte = GetPte(hyperspace, 1);
    if (pte->Present())
    {
        throw OutOfMemoryException();
    }

    Pte temp(Pte::Type::Physical);
    temp.Global(true);
    temp.Permissions(permissions);
    temp.PhysicalAddress(address);
    pte->Update(temp);
}


HyperspaceMapping::~HyperspaceMapping()
{
    Pte *pte = GetPte(hyperspace, 1);
    assert(pte->Present());

    Pte temp(Pte::Type::Invalid);
    pte->Update(temp);
    InvalidateTlb(hyperspace);
}


void *HyperspaceMapping::Address()
{
    return hyperspace;
}
}

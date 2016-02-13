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
        xd = 1;
    }
}


void Pte::Cache(MemoryCache cache)
{
    switch (cache)
    {
    case MemoryCache::WriteBack:
        break;

    case MemoryCache::WriteThrough:
        writeThrough = 1;
        break;

    case MemoryCache::Uncacheable:
        cacheDisable = 1;
        break;

    case MemoryCache::StrongUncacheable:
        writeThrough = 1;
        cacheDisable = 1;
        break;

    case MemoryCache::WriteCombining:
        pat = 1;
        break;
    }
}


void Pte::Global(bool global)
{
    this->global = global;
}


void Pte::Permissions(MemoryPermissions permissions)
{
    assert(permissions != MemoryPermissions::NoAccess);

    xd = (permissions != MemoryPermissions::ReadExecute) &&
         (permissions != MemoryPermissions::ReadWriteExecute);

    write = (permissions == MemoryPermissions::ReadWrite) ||
            (permissions == MemoryPermissions::ReadWriteExecute);
}


physaddr_t Pte::PhysicalAddress()
{
    return pfn * PageSize;
}


void Pte::PhysicalAddress(physaddr_t address)
{
    assert(address % PageSize == 0);
    pfn = address / PageSize;
}


bool Pte::Present()
{
    return present;
}


void Pte::Update(Pte pte)
{
    static_cast<volatile Pte *>(this)->asInt = pte.asInt;
}
}

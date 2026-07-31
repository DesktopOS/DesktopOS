/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Pte class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace Desktop::Kernel
{

    Pte::Pte()
    {
        //
        // Important: the default constructor must not perform any initialization, as it will be called
        // early in boot to initialize the Pte arrays that represent the top level page tables that are
        // already in use.
        //
    }

    Pte::Pte(enum Type type)
        : m_asInt(0)
    {
        switch (type)
        {
        case Type::Physical:
            Hardware.m_present = 1;
            Hardware.m_xd = 1;
            break;

        default:
            Software.m_type = static_cast<uint64_t>(type);
            break;
        }
    }

    void Pte::Cache(MemoryCache cache)
    {
        assert(Present());

        switch (cache)
        {
        case MemoryCache::WriteBack:
            break;

        case MemoryCache::WriteThrough:
            Hardware.m_wt = 1;
            break;

        case MemoryCache::Uncacheable:
            Hardware.m_cd = 1;
            break;

        case MemoryCache::StrongUncacheable:
            Hardware.m_wt = 1;
            Hardware.m_cd = 1;
            break;

        case MemoryCache::WriteCombining:
            Hardware.m_pat = 1;
            break;
        }
    }

    void Pte::Global(bool global)
    {
        assert(Present());
        Hardware.m_global = global;
    }

    bool Pte::Invalid()
    {
        return Software.m_type == static_cast<uint64_t>(Type::Invalid);
    }

    void Pte::Permissions(MemoryPermissions permissions)
    {
        assert(Present());
        assert(permissions != MemoryPermissions::NoAccess);

        Hardware.m_xd = (permissions != MemoryPermissions::ReadExecute) &&
                        (permissions != MemoryPermissions::ReadWriteExecute);

        Hardware.m_write = (permissions == MemoryPermissions::ReadWrite) ||
                           (permissions == MemoryPermissions::ReadWriteExecute);
    }

    physaddr_t Pte::PhysicalAddress()
    {
        assert(Present());
        return Hardware.m_pfn * PageSize;
    }

    void Pte::PhysicalAddress(physaddr_t address)
    {
        assert(Present());
        assert(address % PageSize == 0);
        Hardware.m_pfn = address / PageSize;
    }

    bool Pte::Present()
    {
        return Hardware.m_present;
    }

    bool Pte::Reserved()
    {
        return Software.m_type == static_cast<uint64_t>(Type::Reserved);
    }

    void Pte::Update(Pte pte)
    {
        static_cast<volatile Pte *>(this)->m_asInt = pte.m_asInt;
    }
}

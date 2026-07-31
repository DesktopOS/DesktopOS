/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   PageDatabaseEntry class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace Desktop::Kernel
{

    PageDatabaseEntry::PageDatabaseEntry(enum Type type, Pte *mappingPte)
    {
        assert((reinterpret_cast<uintptr_t>(mappingPte) & 3) == 0);
        this->mappingPte = mappingPte;
        this->type = type;
    }

    Pte *PageDatabaseEntry::MappingPte()
    {
        return reinterpret_cast<Pte *>(reinterpret_cast<uintptr_t>(mappingPte) & ~3UL);
    }

    physaddr_t PageDatabaseEntry::PhysicalAddress()
    {
        return (this - pageDatabase) * PageSize;
    }

    enum PageDatabaseEntry::Type PageDatabaseEntry::Type()
    {
        return type;
    }

    void PageDatabaseEntry::Type(enum Type type)
    {
        this->type = type;
    }
}

/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   PageDatabaseEntry class
*   Muon Kernel Core Component
**********************************************************/
#include <private/memory.h>

namespace Muon::Kernel {

PageDatabaseEntry::PageDatabaseEntry(enum Type type, Pte *mappingPte)
{
    this->type = type;
    this->mappingPte = mappingPte;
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

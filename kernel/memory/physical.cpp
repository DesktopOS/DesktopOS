/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Physical memory routines
*   Muon Kernel Core Component
**********************************************************/
#include <private/memory.h>

namespace Muon::Kernel {

PageList freePageList;
PageDatabaseEntry *pageDatabase;
PageDatabaseEntry *pageDatabaseEnd;


physaddr_t AllocatePage()
{
    DisabledInterruptsRegion dir;

    if (freePageList.empty())
    {
        throw OutOfMemoryException();
    }

    auto &entry = freePageList.front();
    return entry.PhysicalAddress();
}

void FreePage(physaddr_t address)
{
    DisabledInterruptsRegion dir;

    freePageList.push_front(*GetPageEntry(address));
}

PageDatabaseEntry *GetPageEntry(physaddr_t address)
{
    auto entry = &pageDatabase[address / PageSize];
    if (entry < pageDatabaseEnd)
    {
        return entry;
    }
    else
    {
        return nullptr;
    }
}
}

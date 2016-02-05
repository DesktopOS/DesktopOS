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


PageDatabaseEntry *GetPageEntry(physaddr_t physicalAddress)
{
    auto entry = &pageDatabase[physicalAddress / PageSize];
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

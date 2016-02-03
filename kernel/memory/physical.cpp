/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Physical memory routines
*   Muon Kernel Core Component
**********************************************************/
#include <private/memory.h>

namespace Muon::Kernel {

class PageDatabaseEntry
{
public:
    enum class Type
    {
        Free,
        InUse,
        Invalid
    };

    Pte *MappingPte;
};

static PageDatabaseEntry *pageDatabase;

void InitializePageDatabase(uintptr_t highestAvailable, uintptr_t topOfRange)
{
    if (!highestAvailable || !topOfRange)
    {
        Panic("The memory map provided by the boot loader is invalid");
    }

    //
    // The page database ends at the end of the supplied memory region or 1 GB, whichever is first.
    // At this stage of boot, the first 1 GB of RAM is identity-mapped.
    //
    topOfRange = std::min(topOfRange, 0x40000000UL);

    //
    // Calculate the size needed for the page database based on the highest available memory
    // address, and start the database at that distance from the top of the available range.
    //
    pageDatabase = reinterpret_cast<PageDatabaseEntry *>(
        topOfRange - highestAvailable / PageSize * sizeof(PageDatabaseEntry));

    DbgPrintf("Page database = %p-%p", pageDatabase, topOfRange);
}
}

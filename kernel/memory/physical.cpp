/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Physical memory routines
*   Muon Kernel Core Component
**********************************************************/
#include <private/memory.h>

extern void *__kernel_mapping_start;

namespace Muon::Kernel {

class PageDatabaseEntry
{
public:
    enum class Type
    {
        Reserved,
        Free,
        InUse
    };

    void Initialize(Type type, Pte *mappingPte)
    {
        this->type = type;
        this->mappingPte = mappingPte;
    }

    Pte *MappingPte()
    {
        return reinterpret_cast<Pte *>(reinterpret_cast<uintptr_t>(mappingPte) & ~3UL);
    }

    physaddr_t PhysicalAddress();

    Type GetType()
    {
        return type;
    }

private:
    union
    {
        Pte *mappingPte;
        Type type : 3;
    };
};

static PageDatabaseEntry *pageDatabase;
static PageDatabaseEntry *pageDatabaseEnd;

physaddr_t PageDatabaseEntry::PhysicalAddress()
{
    return (this - pageDatabase) * PageSize;
}

static PageDatabaseEntry *GetPageEntry(uintptr_t physicalAddress)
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

void InitializePageDatabase(uint64_t highestAvailable, uint64_t topOfRange)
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
    auto start = topOfRange - highestAvailable / PageSize * sizeof(PageDatabaseEntry);
    pageDatabase = reinterpret_cast<PageDatabaseEntry *>(AddPtr(&__kernel_mapping_start, start));

    //
    // pageDatabaseEnd is one byte beyond the last entry.
    //
    auto end = topOfRange;
    pageDatabaseEnd = reinterpret_cast<PageDatabaseEntry *>(AddPtr(&__kernel_mapping_start, end));

    DbgPrintf("Page database = %p-%p", pageDatabase, pageDatabaseEnd);

    //
    // Initialize each page as reserved, except for the page database pages, which are in use. Some
    // of the reserved pages will be converted to other types later.
    //
    for (auto entry = pageDatabase; entry < pageDatabaseEnd; ++entry)
    {
        auto type = PageDatabaseEntry::Type::Reserved;
        if ((entry->PhysicalAddress() >= start) && (entry->PhysicalAddress() < end))
        {
            type = PageDatabaseEntry::Type::InUse;
        }

        entry->Initialize(type, nullptr);
    }
}
}

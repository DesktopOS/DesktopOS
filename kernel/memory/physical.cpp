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

    enum Type Type()
    {
        return type;
    }

    void Type(enum Type type)
    {
        this->type = type;
    }

private:
    union
    {
        Pte *mappingPte;
        enum Type type : 3;
    };
};

static PageDatabaseEntry *pageDatabase;
static PageDatabaseEntry *pageDatabaseEnd;

physaddr_t PageDatabaseEntry::PhysicalAddress()
{
    return (this - pageDatabase) * PageSize;
}

static PageDatabaseEntry *GetPageEntry(physaddr_t physicalAddress)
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

template <class T> T PageAlign(T address)
{
    return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) & ~(PageSize - 1));
}

template <class T> size_t PagesInSpan(T address, size_t size)
{
    return ((reinterpret_cast<uintptr_t>(address) & (PageSize - 1)) + size + PageSize - 1) / PageSize;
}

void Boot::InitializePageDatabase(physaddr_t highestAvailable, physaddr_t topOfRange)
{
    if (!highestAvailable || !topOfRange || highestAvailable % PageSize || topOfRange % PageSize)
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
    pageDatabase = reinterpret_cast<PageDatabaseEntry *>(PhysicalAddressToVirtual(start));

    //
    // pageDatabaseEnd is one byte beyond the last entry.
    //
    auto end = topOfRange;
    pageDatabaseEnd = reinterpret_cast<PageDatabaseEntry *>(PhysicalAddressToVirtual(end));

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

void Boot::MarkPageRangeFree(physaddr_t address, size_t size)
{
    //
    // Do not mark partial pages as available, in case part of the page is reserved for some other
    // use.
    //
    if (size < PageSize)
    {
        return;
    }

    auto start = AlignUp(address, PageSize);
    auto end = AlignDown(address + size, PageSize);

    DbgPrintf("Marking %llx-%llx free", start, end);

    for (auto i = start; i < end; i += PageSize)
    {
        auto entry = GetPageEntry(i);

        //
        // The page must exist in the memory map and not have already been marked.
        //
        if (!entry || (entry->Type() != PageDatabaseEntry::Type::Reserved))
        {
            Panic("The memory map provided by the boot loader is invalid2");
        }
        else if (entry->Type() == PageDatabaseEntry::Type::InUse)
        {
            //
            // The page may have already been marked as in-use.
            //
            continue;
        }

        entry->Type(PageDatabaseEntry::Type::Free);
    }
}

void Boot::MarkPageRangeInUse(physaddr_t address, size_t size)
{
    //
    // Ensure that the entirety of the pages involved are marked, even if the specified range
    // contains partial pages.
    //
    auto pages = PagesInSpan(address, size);
    address = PageAlign(address);

    DbgPrintf("Marking %llx-%llx in-use", address, address + pages * PageSize);

    for (auto i = address; i < address + pages * PageSize; i += PageSize)
    {
        auto entry = GetPageEntry(i);

        //
        // The page must exist in the memory map and not have already been marked in-use.
        //
        if (!entry || (entry->Type() == PageDatabaseEntry::Type::InUse))
        {
            Panic("The memory map provided by the boot loader is invalid");
        }

        entry->Type(PageDatabaseEntry::Type::InUse);
    }
}

void *Boot::PhysicalAddressToVirtual(physaddr_t address)
{
    //
    // Address must be within the first 1 GB of RAM.
    //
    assert(address < 0x40000000UL);
    return AddPtr(&__kernel_mapping_start, address);
}
}

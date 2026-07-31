/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Physical memory routines
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace Desktop::Kernel
{

    PageList freePageList;
    PageList zeroPageList;
    static Spinlock pageListLock;
    PageDatabaseEntry *pageDatabase;
    PageDatabaseEntry *pageDatabaseEnd;

    static void ZeroPage(physaddr_t physical);

    physaddr_t AllocatePage(bool zeroed)
    {
        Lock::Region lock(pageListLock);

        if (zeroed)
        {
            if (zeroPageList.empty())
            {
                if (freePageList.empty())
                {
                    throw OutOfMemoryException();
                }

                auto &entry = freePageList.front();
                freePageList.pop_front();
                ZeroPage(entry.PhysicalAddress());
                return entry.PhysicalAddress();
            }

            auto &entry = zeroPageList.front();
            zeroPageList.pop_front();
            return entry.PhysicalAddress();
        }

        if (freePageList.empty())
        {
            if (zeroPageList.empty())
            {
                throw OutOfMemoryException();
            }

            auto &entry = zeroPageList.front();
            zeroPageList.pop_front();
            return entry.PhysicalAddress();
        }

        auto &entry = freePageList.front();
        freePageList.pop_front();
        return entry.PhysicalAddress();
    }

    void FreePage(physaddr_t address)
    {
        auto entry = GetPageEntry(address);
        if (!entry)
        {
            throw AccessViolationException();
        }

        entry->Type(PageDatabaseEntry::Type::Free);

        Lock::Region lock(pageListLock);
        freePageList.push_front(*entry);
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

    void ZeroPage(physaddr_t physical)
    {
        HyperspaceMapping mapping(physical, MemoryPermissions::ReadWrite);
        memset(mapping.Address(), 0, PageSize);
    }
}

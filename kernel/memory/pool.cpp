/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Pool support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace Desktop::Kernel
{

    static constexpr size_t numPages = 0x40000;
    static std::bitset<numPages> pageBitmap;
    static void *const poolBase = reinterpret_cast<void *>(0xfffffe8000000000);
    static size_t searchOffset;
    static Spinlock poolLock;

    void *AllocatePool(size_t size, MemoryPermissions permissions)
    {
        assert((permissions == MemoryPermissions::Read) ||
               (permissions == MemoryPermissions::ReadWrite));

        void *start = ReserveMapping(size);

        size_t highest = 0;
        size_t pages = size / PageSize;

        try
        {
            for (; highest < pages; ++highest)
            {
                MapPage(AddPtr(start, highest * PageSize), AllocatePage(false), permissions);
            }
        }
        catch (OutOfMemoryException &e)
        {
            for (size_t i = 0; i < highest; ++i)
            {
                UnmapPage(AddPtr(start, i * PageSize), true);
            }

            FreeReservation(start, size);
            DbgPrintf("Out of physical memory (%zu pages requested)", pages);
            throw;
        }

        return start;
    }

    void CommitPages(void *start, size_t size, MemoryPermissions permissions)
    {
        assert(start >= poolBase);

        uintptr_t offset =
            (reinterpret_cast<uintptr_t>(start) - reinterpret_cast<uintptr_t>(poolBase)) / PageSize;

        size_t highest = 0;
        size_t pages = PagesInSpan(start, size);

        try
        {
            for (; highest < pages; ++highest)
            {
                assert(pageBitmap[offset + highest] != false);
                MapPage(AddPtr(start, highest * PageSize), AllocatePage(false), permissions);
            }
        }
        catch (OutOfMemoryException &e)
        {
            for (size_t i = 0; i < highest; ++i)
            {
                assert(pageBitmap[offset + i] != false);
                UnmapPage(AddPtr(start, i * PageSize), true);
            }

            DbgPrintf("Out of physical memory (%zu pages requested)", pages);
            throw;
        }
    }

    void DecommitPages(void *address, size_t size)
    {
        size = AlignUp(size, PageSize);
        assert(address >= poolBase);

        uintptr_t offset =
            (reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(poolBase)) / PageSize;

        size_t pages = size / PageSize;

        for (size_t i = 0; i < pages; ++i)
        {
            assert(pageBitmap[offset + i] != false);
            UnmapPage(AddPtr(address, i * PageSize), true);
        }
    }

    void FreePool(void *address, size_t size)
    {
        DecommitPages(address, size);
        FreeReservation(address, size);
    }

    void FreeReservation(void *address, size_t size)
    {
        size = AlignUp(size, PageSize);
        assert(address >= poolBase);

        uintptr_t offset =
            (reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(poolBase)) / PageSize;

        size_t pages = size / PageSize;

        Lock::Region lock(poolLock);
        for (size_t i = 0; i < pages; ++i)
        {
            assert(pageBitmap[offset + i] != false);
            FreePte(AddPtr(address, i * PageSize));
            pageBitmap[offset + i] = false;
        }
    }

    void *MapIoSpace(physaddr_t physical, size_t size, MemoryPermissions permissions, MemoryCache cache)
    {
        size = PagesInSpan(physical, size) * PageSize;
        auto offset = PageOffset(physical);
        physical = PageAlign(physical);

        void *address = ReserveMapping(size);
        for (size_t i = 0; i < size; i += PageSize)
        {
            MapPage(AddPtr(address, i), physical + i, permissions, cache);
        }

        return AddPtr(address, offset);
    }

    void *ReserveMapping(size_t size)
    {
        size = AlignUp(size, PageSize);

        Lock::Region lock(poolLock);

        size_t highest = 0;
        size_t num = 0;
        size_t offset = searchOffset;
        size_t pages = size / PageSize;

        for (size_t i = 0; i < numPages; ++i, ++searchOffset)
        {
            if (searchOffset >= numPages)
            {
                num = 0;
                offset = 0;
                searchOffset = 0;
            }

            if (pageBitmap[searchOffset] != false)
            {
                num = 0;
                offset = searchOffset + 1;
                continue;
            }

            if (++num == pages)
            {
                ++searchOffset;
                try
                {
                    for (; highest < pages; ++highest)
                    {
                        ReservePte(AddPtr(poolBase, (offset + highest) * PageSize));
                        pageBitmap[offset + highest] = true;
                    }
                }
                catch (OutOfMemoryException &e)
                {
                    for (size_t j = 0; j < highest; ++j)
                    {
                        FreePte(AddPtr(poolBase, (offset + j) * PageSize));
                        pageBitmap[offset + j] = false;
                    }

                    DbgPrintf("Cannot reserve page mapping (%zu pages requested)", pages);
                    throw;
                }

                return AddPtr(poolBase, offset * PageSize);
            }
        }

        DbgPrintf("Out of address space (%zu pages requested)", pages);
        throw OutOfMemoryException();
    }

    void UnmapIoSpace(void *address, size_t size)
    {
        assert(address >= poolBase);
        size = PagesInSpan(address, size) * PageSize;
        address = PageAlign(address);

        for (size_t i = 0; i < size; i += PageSize)
        {
            UnmapPage(AddPtr(address, i), false);
        }

        FreeReservation(address, size);
    }
}

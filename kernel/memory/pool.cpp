/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Pool support
*   Muon Kernel Core Component
**********************************************************/
#include <private/memory.h>

namespace Muon::Kernel {

static constexpr size_t numPages = 0x40000;
static std::bitset<numPages> pageBitmap;
static void * const poolBase = reinterpret_cast<void *>(0xfffffe8000000000);
static size_t searchOffset;


void *AllocatePool(size_t size, MemoryPermissions permissions)
{
    assert((permissions == MemoryPermissions::Read) ||
           (permissions == MemoryPermissions::ReadWrite));

    DisabledInterruptsRegion dir;

    void *start = ReserveMapping(size);
    uintptr_t offset =
        (reinterpret_cast<uintptr_t>(start) - reinterpret_cast<uintptr_t>(poolBase)) / PageSize;

    size_t pages = size / PageSize;

    try
    {
        for (size_t i = 0; i < pages; ++i)
        {
            MapPage(AddPtr(start, i * PageSize), AllocatePage(false), permissions);
            pageBitmap[offset + i] = true;
        }
    }
    catch (OutOfMemoryException &e)
    {
        for (size_t i = 0; i < pages; ++i)
        {
            if (pageBitmap[offset + i] != false)
            {
                FreePte(AddPtr(start, i * PageSize), true);
                pageBitmap[offset + i] = false;
            }
            else
            {
                DbgPrintf("Out of physical memory (%zu pages requested)", pages);
                return nullptr;
            }
        }
    }

    DbgPrintf("Allocated %zu pages at address %p", pages, start);
    return start;
}


void FreePool(void *address, size_t size)
{
    assert((size % PageSize) == 0);
    assert(address >= poolBase);

    DisabledInterruptsRegion dir;

    uintptr_t offset =
        (reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(poolBase)) / PageSize;

    size_t pages = size / PageSize;
    for (size_t i = 0; i < pages; ++i)
    {
        assert(pageBitmap[offset + i] != false);
        FreePte(AddPtr(address, i * PageSize), true);
        pageBitmap[offset + i] = false;
    }
}


void *MapIoSpace(physaddr_t physical, size_t size, MemoryPermissions permissions, MemoryCache cache)
{
    assert((physical % PageSize) == 0);
    assert((size % PageSize) == 0);

    DisabledInterruptsRegion dir;

    void *address = ReserveMapping(size);
    for (size_t i = 0; i < size; i += PageSize)
    {
        MapPage(AddPtr(address, i), physical + i, permissions, cache);
    }

    return address;
}


void *ReserveMapping(size_t size)
{
    assert((size % PageSize) == 0);

    DisabledInterruptsRegion dir;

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
                for (size_t j = 0; j < pages; ++j)
                {
                    ReservePte(AddPtr(poolBase, (offset + j) * PageSize));
                    pageBitmap[offset + j] = true;
                }
            }
            catch (OutOfMemoryException &e)
            {
                for (size_t j = 0; j < pages; ++j)
                {
                    if (pageBitmap[offset + j] != false)
                    {
                        FreePte(AddPtr(poolBase, (offset + j) * PageSize), false);
                        pageBitmap[offset + j] = false;
                    }
                    else
                    {
                        break;
                    }
                }

                DbgPrintf("Cannot reserve page mapping (%zu pages requested)", pages);
                throw;
            }

            DbgPrintf("Reserved %zu pages at address %p", pages, AddPtr(poolBase, offset * PageSize));
            return AddPtr(poolBase, offset * PageSize);
        }
    }

    DbgPrintf("Out of address space (%zu pages requested)", pages);
    throw OutOfMemoryException();
}
}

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
static constexpr uintptr_t poolBase = 0xfffffe8000000000;
static size_t searchOffset;


void *AllocatePool(size_t size, MemoryPermissions permissions)
{
    assert((permissions == MemoryPermissions::Read) ||
           (permissions == MemoryPermissions::ReadWrite));

    DisabledInterruptsRegion dir;

    void *start = ReserveMapping(size);
    uintptr_t offset = (reinterpret_cast<uintptr_t>(start) - poolBase) / PageSize;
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
            if (pageBitmap[offset + i])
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
    assert(reinterpret_cast<uintptr_t>(address) >= poolBase);

    DisabledInterruptsRegion dir;

    uintptr_t offset = (reinterpret_cast<uintptr_t>(address) - poolBase) / PageSize;
    size_t pages = size / PageSize;
    for (size_t i = 0; i < pages; ++i)
    {
        assert(pageBitmap[offset + i]);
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
    for (size_t i = 0; i < size; ++i)
    {
        MapPage(AddPtr(address, i * PageSize), physical + i * PageSize, permissions, cache);
    }

    return address;
}


void *ReserveMapping(size_t size)
{
    assert((size % PageSize) == 0);

    DisabledInterruptsRegion dir;

    size_t offset;
    size_t pages = size / PageSize;
    uintptr_t start = 0;
    size_t x;

    for (size_t i = 0; i < numPages; ++i)
    {
        for (x = 0; x < pages; ++x, ++i, ++searchOffset)
        {
            if (searchOffset >= numPages)
            {
                break;
            }

            if (pageBitmap[searchOffset])
            {
                break;
            }
        }

        if (x == pages)
        {
            offset = searchOffset - x;
            start = poolBase + PageSize * offset;
            break;
        }

        if (++searchOffset >= numPages)
        {
            searchOffset = 0;
        }
    }

    if (!start)
    {
        DbgPrintf("Out of address space (%zu pages requested)", pages);
        return nullptr;
    }

    try
    {
        for (size_t i = 0; i < pages; ++i)
        {
            ReservePte(reinterpret_cast<void *>(start + (i * PageSize)));
            pageBitmap[offset + i] = true;
        }
    }
    catch (OutOfMemoryException &e)
    {
        for (size_t i = 0; i < pages; ++i)
        {
            if (pageBitmap[offset + i])
            {
                FreePte(reinterpret_cast<void *>(start + i * PageSize), false);
                pageBitmap[offset + i] = false;
            }
            else
            {
                break;
            }
        }

        DbgPrintf("Cannot reserve page mapping (%zu pages requested)", pages);
        throw;
    }

    DbgPrintf("Reserved %zu pages at address %p", pages, start);
    return reinterpret_cast<void *>(start);
}
}

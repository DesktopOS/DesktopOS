/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Physical memory routines
*   Muon Kernel Core Component
**********************************************************/
#include <internal/memory.h>

namespace Muon::Kernel {

std::atomic<size_t> FreePageCount;
size_t TotalPageCount;

size_t GetFreePageCount()
{
    return FreePageCount;
}

size_t GetTotalPageCount()
{
    return TotalPageCount;
}

void ReservePhysicalMemory(PhysicalAddress address, size_t size)
{
}
}

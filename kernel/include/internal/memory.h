/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Memory manager (internal)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstdint>
#include <muon/types.h>

namespace Muon::Kernel
{
    typedef uint64_t physaddr_t;

    constexpr unsigned PageSize = 0x1000;

    void *AllocatePool(size_t size, MemoryPermissions permissions);
    void CommitPages(void *start, size_t size, MemoryPermissions permissions);
    void DecommitPages(void *address, size_t size);
    void FreeReservation(void *address, size_t size);
    void *GetBaseKernelAddress();
    void *MapIoSpace(physaddr_t address,
                     size_t size,
                     MemoryPermissions permissions,
                     MemoryCache cache = MemoryCache::WriteBack);

    void ProtectPages(void *start, size_t size, MemoryPermissions permissions);
    void *ReserveMapping(size_t size);
    void UnmapIoSpace(void *address, size_t size);
}

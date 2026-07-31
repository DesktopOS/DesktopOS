/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <muon/types.h>

namespace Desktop::Kernel
{
    typedef uint64_t physaddr_t;

    Export void *MapIoSpace(physaddr_t address,
                            size_t size,
                            MemoryPermissions permissions,
                            MemoryCache cache = MemoryCache::WriteBack);

    Export void UnmapIoSpace(void *address, size_t size);
}

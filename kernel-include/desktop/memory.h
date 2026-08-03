/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {
typedef uint64_t physaddr_t;

Export void *mapIoSpace(physaddr_t address, size_t size, MemoryPermissions permissions,
                        MemoryCache cache = MemoryCache::kWriteBack);

Export void unmapIoSpace(void *address, size_t size);
} // namespace desktop::kernel

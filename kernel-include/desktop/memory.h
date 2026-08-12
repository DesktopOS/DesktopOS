/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/intrusive_ptr.hpp>
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {
typedef uint64_t physaddr_t;

// The address space a process's memory lives in. The class itself is internal to the kernel; this
// declaration is here so that Process can hold one.
class AddressSpace;
typedef boost::intrusive_ptr<AddressSpace> AddressSpaceRef;

void *mapIoSpace(physaddr_t address, size_t size, MemoryPermissions permissions,
                 MemoryCache cache = MemoryCache::kWriteBack);

void unmapIoSpace(void *address, size_t size);
} // namespace desktop::kernel

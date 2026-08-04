/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtual Memory Address Range system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include "base/system/handle.h"
#include <base/system/systemcall.h>
#include <cstdint>
#include <stddef.h>

namespace desktop::base {

// Allocates local memory within the specified virtual memory address range.
//
// The operating system may round the specified size up. The start address must be page-aligned. The
// entire memory region must fit within the specified VMAR. If the requested start address is 0, the
// operating system will select a start address.
//
// For each page within the region, if there is:
// - no page present, a new page is allocated.
// - an existing local page present, the page is skipped.
// - an existing writable pageset mapping, the operation fails.
// - an existing pageset mapping, the content of that page is copied into the new local page.
//
// On return, start will contain the starting virtual address. If any part of the operation fails,
// the entire call fails and the memory region remains unchanged.
// SystemCall SystemCallError vmarAlloc(VmarHandle vmar, uintptr_t requestedStart, size_t size,
//                                     uintptr_t *start);

// Maps a pageset into a virtual memory address range.
//
// The operating system may round the specified size up. The start address must be page-aligned. The
// entire memory region must fit within the specified VMAR. If the requested start address is 0, the
// operating system will select a start address.
//
// The pagesetOffset must be a multiple of page size.
//
// On return, start will contain the starting virtual address. If any part of the operation fails,
// the entire call fails and the memory region remains unchanged.
// SystemCall SystemCallError vmarMap(VmarHandle vmar, uintptr_t requestedStart, size_t size,
//                                   long protection, long cacheAttributes, PagesetHandle pageset,
//                                   size_t pagesetOffset, uintptr_t *start);

// Reserves a virtual memory address range in the specified address space.
//
// The operating system may round the specified size up. On return, start will contain the starting
// virtual address of the region and vmarHandle will contain a handle to the region.
// SystemCall SystemCallError vmarReserve(AddressSpaceHandle addressSpace, size_t size,
//                                       uintptr_t *start, VmarHandle *vmar);
} // namespace desktop::base

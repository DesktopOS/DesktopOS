/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtual Memory Address Range system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// Reserves a virtual memory address range in the specified address space.
//
// The operating system may round the specified size up. On return, start will contain the starting
// virtual address of the region and vmar will contain a handle to the region.
//
// The reservation lives as long as the handle. Closing the last one releases every page allocated
// within it and returns the addresses to the address space.
SystemCall SystemCallError vmarReserve(AddressSpaceHandle addressSpace, size_t size,
                                       uintptr_t *start, VmarHandle *vmar);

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
// A page is allocated when it is first touched rather than here, so a region larger than the memory
// backing it costs nothing until it is used. That is not a state the list above can distinguish:
// an allocated page reads as zero whether or not it has been touched yet, so one that has not is an
// existing local page like any other.
//
// On return, start will contain the starting virtual address. If any part of the operation fails,
// the entire call fails and the memory region remains unchanged.
SystemCall SystemCallError vmarAlloc(VmarHandle vmar, uintptr_t requestedStart, size_t size,
                                     uintptr_t *start);

// Releases a range within a virtual memory address range.
//
// The start address must be page-aligned and the operating system may round the size up. Whatever
// is backed within the region is unmapped and the addresses return to the VMAR, which may hand
// them out again.
//
// Part of the region naming nothing is not a failure. The C library releases memory on paths where
// it cannot know what survived, and a region that is already free is in the state the caller asked
// for.
SystemCall SystemCallError vmarFree(VmarHandle vmar, uintptr_t start, size_t size);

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
//
// The eight parameters below are two more than the six registers a call has, so protection and
// cache attributes have to become one packed argument before this can be uncommented.
// SystemCall SystemCallError vmarMap(VmarHandle vmar, uintptr_t requestedStart, size_t size,
//                                   long protection, long cacheAttributes, PagesetHandle pageset,
//                                   size_t pagesetOffset, uintptr_t *start);
} // namespace desktop::base

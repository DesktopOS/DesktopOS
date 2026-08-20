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

namespace desktop {

// What vmarMap is asked for. It is a block in memory rather than a list of arguments because the
// call needs seven of them and there are six argument registers -- and because a mapping has more
// still to say later, which a register would have nowhere to put.
//
// The protection and cache attributes are MemoryPermissions and MemoryCache from desktop/types.h,
// widened. They are not spelled as those types here so that this header stays what it is: a
// declaration of the interface that costs a program nothing but stddef and stdint to include.
struct VmarMapRequest {
  VmarHandle vmar;
  uintptr_t requestedStart;
  size_t size;
  long protection;
  long cacheAttributes;
  PagesetHandle pageset;
  size_t pagesetOffset;
};
} // namespace desktop

namespace desktop::base {

// Reserves a virtual memory address range in the specified address space.
//
// The operating system may round the specified size up. On entry, start contains the requested
// starting virtual address, which must be page-aligned, or 0 to let the operating system select
// one. On return, start will contain the starting virtual address of the region and vmar will
// contain a handle to the region.
//
// A requested address that is not free fails with kExists, and one outside the address space's
// arena with kOutOfBounds. Neither is answered with a different address: a caller that named one
// did so because nothing else will do, which is what a loader placing an image at the address the
// image was linked for is doing.
//
// Reservations the operating system places are separated by a page of untouched address space, so
// that running off the end of one faults rather than reaching the next. Requested ones are not,
// because the gap is part of choosing an address and this address was chosen elsewhere.
//
// The reservation lives as long as the handle. Closing the last one releases every page allocated
// within it and returns the addresses to the address space.
SystemCall SystemCallError vmarReserve(AddressSpaceHandle addressSpace, size_t size,
                                       uintptr_t *start, VmarHandle *vmar);

// Allocates local memory within the specified virtual memory address range with the requested
// protection.
//
// The operating system may round the specified size up. The start address must be page-aligned. The
// entire memory region must fit within the specified VMAR. If the requested start address is 0, the
// operating system will select a start address.
//
// For each page within the region, if there is:
// - no page present, a new page is allocated.
// - an existing local page present, the page is skipped.
// - a read-only pageset mapping, the page becomes copy-on-write.
// - a writable pageset mapping, the operation fails with kInvalid.
//
// A copy-on-write page reads as the pageset's page until it is written to, and the first write to
// it is what copies it into a new local page. Nothing is copied by this call: a region that is read
// and never written costs no memory at all, and one that is written to a page at a time costs a
// page at a time.
//
// So it is not a snapshot. A write made through some other mapping of the same pageset is visible
// through a page that has not been written to yet, and stops being visible from the write that
// copies it. For the same reason, a page the pageset allocates after this call can appear if
// nothing has touched that address in between. What is certain either way is that the pageset keeps
// its own page: a write here is never a write to it, and every other mapping of it goes on showing
// what it always did.
//
// A page the pageset never allocated has nothing to copy and is the first case above, a new page of
// zeroes.
//
// A writable pageset mapping is refused because copying it would silently disconnect the caller
// from writes that other mappings of those pages can still make and see.
//
// Protection may be kNoAccess. Such a mapping still claims its addresses, but its immutable
// protection ceiling is also kNoAccess, so it can never be made accessible with vmarProtect.
//
// A page is allocated when it is first touched rather than here, so a region larger than the memory
// backing it costs nothing until it is used. That is not a state the list above can distinguish:
// an allocated page reads as zero whether or not it has been touched yet, so one that has not is an
// existing local page like any other.
//
// On return, start will contain the starting virtual address. If any part of the operation fails,
// the entire call fails and the memory region remains unchanged.
SystemCall SystemCallError vmarAlloc(VmarHandle vmar, uintptr_t requestedStart, size_t size,
                                     long protection, uintptr_t *start);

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
// Only pages the pageset has allocated are produced. Touching an address the mapping covers whose
// page the pageset has not claimed faults the way an address nothing covers does, because a pageset
// says which of its pages exist and a mapping only says where they appear.
//
// Protection may be kNoAccess. Unlike leaving the addresses unmapped, the mapping claims them and
// keeps the pageset alive. Its immutable protection ceiling is also kNoAccess, so vmarProtect can
// never make it accessible.
//
// The pages belong to the pageset rather than to the mapping. Releasing the addresses, or releasing
// the whole reservation, takes the mapping away and leaves the pages, which is what lets the same
// pageset be mapped somewhere else at the same time -- in this address space or another one. The
// pages go when nothing names the pageset any more, and a mapping names it: a pageset outlives the
// handle it was created with for as long as anything still maps it.
//
// On return, start will contain the starting virtual address. If any part of the operation fails,
// the entire call fails and the memory region remains unchanged.
SystemCall SystemCallError vmarMap(const VmarMapRequest *request, uintptr_t *start);

// Changes the protection of existing mappings within a virtual memory address range.
//
// The start address must be page-aligned and the operating system may round the size up. Every
// page in the resulting range must be mapped and must fit within the specified VMAR; a hole fails
// with kNotFound and a range outside the VMAR with kOutOfBounds.
//
// Protection may be kNoAccess. A page remains part of its mapping and keeps its contents while no
// access is allowed, so a later call can restore it.
//
// A mapping's protection can never exceed the protection it was created with. Reducing protection
// does not lower that immutable ceiling: a later call may restore any combination the original
// mapping conveyed, provided the VMAR handle passed to that call also carries the corresponding
// read, write and execute rights. No kAlloc right is required.
//
// A range may cross adjacent mappings when every one permits the requested protection. If any
// validation, coverage, rights or memory check fails, every mapping and page in the range keeps the
// protection it had before the call.
SystemCall SystemCallError vmarProtect(VmarHandle vmar, uintptr_t start, size_t size,
                                       long protection);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>

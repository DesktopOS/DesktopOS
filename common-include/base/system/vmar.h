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

// Reserves a VMAR in an address space. Size may be rounded up; start is a page-aligned
// requested address or zero for automatic placement. On success start and vmar receive
// the selected range. Occupied requested addresses return kExists; addresses outside the
// arena return kOutOfBounds. Explicit placement never silently selects another address.
// Automatic placements leave a page gap between reservations. Closing the last VMAR handle
// releases its mappings and returns the range to the address space.
SystemCall SystemCallError vmarReserve(AddressSpaceHandle addressSpace, size_t size,
                                       uintptr_t *start, VmarHandle *vmar);

// Allocates local memory within a VMAR. Size may be rounded up; start must be page-aligned
// and the range must fit. A zero start asks the kernel to choose an address.
//
// Unmapped pages become demand-zero allocations. Existing local allocations are unchanged.
// Read-only pageset mappings become copy-on-write; writable or non-direct-mapped pagesets
// are rejected with kInvalid. Physical pages are allocated on first touch.
//
// Copy-on-write is not a snapshot: changes through other mappings remain visible until the
// local page is copied on first write. Unallocated source pages produce zeroes. The source
// pageset retains its pages and other mappings are unaffected by local writes.
//
// kNoAccess claims addresses with a permanent kNoAccess protection ceiling; vmarProtect
// cannot make them accessible. On success, start receives the selected address. Failure
// leaves the memory region unchanged.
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

// Maps a pageset into a VMAR. Start and pagesetOffset must be page-aligned; size may be
// rounded up and the range must fit. A zero start lets the kernel select an address.
// Unallocated pageset offsets fault on access. Mappings retain the pageset and releasing
// a mapping does not release its backing pages while other references remain.
//
// kNoAccess still claims the addresses and permanently limits protection to kNoAccess.
// On success start receives the selected address. Failure leaves the region unchanged.
SystemCall SystemCallError vmarMap(const VmarMapRequest *request, uintptr_t *start);

// Changes protection on a fully mapped range within a VMAR. Start must be page-aligned;
// size may be rounded up. Holes return kNotFound and out-of-VMAR ranges kOutOfBounds.
// kNoAccess preserves contents and can later be restored within the mapping's original
// protection ceiling. Corresponding read/write/execute handle rights are required, not
// kAlloc. Adjacent mappings may be covered; any validation failure leaves all unchanged.
SystemCall SystemCallError vmarProtect(VmarHandle vmar, uintptr_t start, size_t size,
                                       long protection);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>

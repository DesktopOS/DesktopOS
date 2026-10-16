/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtual Memory Address Range system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <desktop/types.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop {

// The arguments to vmarMap. A struct in memory because the call needs seven arguments and there are
// six argument registers, and so fields can be added later.
struct VmarMapRequest {
  VmarHandle vmar;
  uintptr_t requestedStart;
  size_t size;
  MemoryPermissions protection;
  MemoryCache cache;
  PagesetHandle pageset;
  size_t pagesetOffset;
};

// The most of a label vmarLabel keeps, counting the terminator.
inline constexpr size_t kVmarLabelLength = 64;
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
// The protection is the allocation's permanent ceiling for reading and writing. It may become
// executable later, within the rights of the handle vmarProtect is called through. kNoAccess
// claims addresses with a permanent kNoAccess ceiling, which vmarProtect cannot make accessible. On
// success, start receives the selected address. Failure leaves the memory region unchanged.
SystemCall SystemCallError vmarAlloc(VmarHandle vmar, uintptr_t requestedStart, size_t size,
                                     MemoryPermissions protection, uintptr_t *start);

// Releases a range within a VMAR.
//
// The start must be page aligned and the size may be rounded up. Anything mapped in the range is
// unmapped and the addresses return to the VMAR for reuse.
//
// Parts of the range that are already free are not an error: the C library releases memory on paths
// where it cannot know what survived.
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
// kNoAccess preserves contents and can later be restored within the mapping's ceiling: a
// pageset mapping's original protection, and vmarAlloc's original protection with execute
// added, unless it was allocated kNoAccess. Corresponding read/write/execute handle rights are
// required, not kAlloc, so making memory executable needs kExecute (see AddressSpaceRights).
// Adjacent mappings may be covered; any validation failure leaves all unchanged.
SystemCall SystemCallError vmarProtect(VmarHandle vmar, uintptr_t start, size_t size,
                                       MemoryPermissions protection);

// Labels a reservation for the kernel's fault reports. `name` says what the reservation holds and
// `base` is the address its own addresses count from: a fault whose program counter is in the
// reservation is reported as `name`+(pc - base). The Loader labels every object it places with its
// name and load bias; see library/loader.md.
//
// A name longer than kVmarLabelLength - 1 keeps its end, and a space or control character in it is
// shown as '?'. An empty name removes the label. Requires
// kAlloc, since it changes what the reservation reports, and replaces any earlier label.
SystemCall SystemCallError vmarLabel(VmarHandle vmar, const char *name, size_t nameLength,
                                     uintptr_t base);

// Writes dirty cache lines in a user range to the point of coherency. A device or another address
// space may read the range after this returns.
SystemCall SystemCallError cacheWriteback(const void *address, size_t size);

// Discards cache lines in a user range after an external writer has finished. The caller must own
// every cache line covered by the range while this runs.
SystemCall SystemCallError cacheInvalidate(void *address, size_t size);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/vmar.calls.h>

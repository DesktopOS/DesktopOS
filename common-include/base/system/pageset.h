/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Pageset system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// Creates a pageset, a container of memory pages that can be shared and mapped.
//
// The size may be rounded up. On return, `pageset` holds a handle to it. A pageset has no address
// until vmarMap maps it.
//
// A new pageset is empty: pages are allocated by pagesetAlloc and produced on first touch through a
// mapping, so an oversized pageset only costs its description.
SystemCall SystemCallError pagesetCreate(size_t size, PagesetHandle *pageset);

// Allocates pages within a pageset.
//
// The offset must be page aligned and the size may be rounded up. The whole range must be within
// the pageset.
//
// Pages are produced on first touch through a mapping, not here, so a large range costs nothing
// until used. Already allocated pages are left alone, so reallocating is free, and the call does
// not report which pages it produced.
//
// If any part fails, the whole call fails and the pageset is unchanged.
SystemCall SystemCallError pagesetAlloc(PagesetHandle pageset, size_t offset, size_t size);

// Grows a pageset to a page-rounded size; shrinking and resizing fixed ranges are refused.
// Requires kAlloc. New anonymous offsets are unclaimed; new pager offsets are claimed
// and empty. Existing mappings retain their bounds and must be remapped to reach growth.
SystemCall SystemCallError pagesetResize(PagesetHandle pageset, size_t size);

// Frees an anonymous pageset's pages in a page-aligned range, which read as zeroes on their next
// access; the range stays allocated. Compressed pages are freed too. Mappings of the range are
// removed, so a store racing the call can be lost.
//
// For an in-memory file that shrank, whose pages past the new end must neither keep their memory
// nor read back their old contents when it grows again. Requires kWrite, since it changes what the
// pages hold. Pager-backed pagesets return kInvalid: their pager discards with pagerDiscardPages.
// Fixed pagesets return kInvalid too.
SystemCall SystemCallError pagesetDiscard(PagesetHandle pageset, size_t offset, size_t size);

// Marks anonymous pages volatile, allowing the kernel to reclaim reconstructible contents.
// Dropped pages read as zeroes on subsequent access. When restoring nonvolatile state,
// retained is nonzero only if no pages were dropped; otherwise rebuild the cached contents.
// Applies to the whole pageset. Pager-backed and fixed pagesets return kInvalid.
SystemCall SystemCallError pagesetSetVolatile(PagesetHandle pageset, long isVolatile,
                                              long *retained);

// Wraps a page-aligned physical range without owning its backing memory. Size rounds up.
// Requires kCreatePhysicalPageset; invalid handles return kBadFile, missing rights kAccess. A range
// containing memory the kernel's allocator manages also returns kAccess: the right covers device
// memory, memory firmware keeps, and pages reserved at boot, not RAM the kernel hands out.
SystemCall SystemCallError pagesetCreatePhysical(SystemHandle system, uintptr_t address,
                                                 size_t size, PagesetHandle *pageset);

// Wraps a physical range whose mappings must use exactly `cacheAttributes`. This is the bounded
// view a driver lends for a device aperture: callers cannot create an alias with another cache
// mode. Requires kCreatePhysicalPageset, and refuses allocatable memory as pagesetCreatePhysical
// does.
SystemCall SystemCallError pagesetCreatePhysicalView(SystemHandle system, uintptr_t address,
                                                     size_t size, long cacheAttributes,
                                                     PagesetHandle *pageset);

// Permanently removes a pageset from every address space. Existing and future accesses fail, even
// through duplicated handles. Requires kRevoke on the pageset.
SystemCall SystemCallError pagesetRevoke(PagesetHandle pageset);

// Allocates a resident, physically contiguous pageset and returns its base address.
// Size rounds to an allocator block aligned to its extent; oversized requests return
// kOutOfBounds. addressLimit restricts physical addresses, with zero meaning unbounded.
// Requires kCreateContiguousPageset on system. Invalid/wrong-kind handles return kBadFile;
// missing rights return kAccess.
SystemCall SystemCallError pagesetCreateContiguous(SystemHandle system, size_t size,
                                                   uintptr_t addressLimit, PagesetHandle *pageset,
                                                   uintptr_t *address);

// Creates a pageset over individually allocated physical pages, and reports where each page is.
//
// The size is rounded up to whole pages. `addresses` must have room for one uintptr_t per rounded
// page, in pageset-offset order. Every page exists and is zeroed before the call returns, and the
// pageset owns them until its last reference goes away. The kernel orders the pages by physical
// address, so adjacent frames can be combined into scatter/gather runs by a device driver.
//
// `addressLimit` has the same meaning it does for pagesetCreateContiguous. This call reveals the
// physical location of memory and therefore requires kCreateScatterPageset on `system`.
SystemCall SystemCallError pagesetCreateScatter(SystemHandle system, size_t size,
                                                uintptr_t addressLimit, PagesetHandle *pageset,
                                                uintptr_t *addresses);

// Returns the archive the system booted from, which contains the first program's image.
//
// On return, `pageset` holds a handle to a pageset over it and `size` its size, rounded up to whole
// pages. tools/mkbootarchive.py writes the format and <desktop/boot_archive.h> reads it.
//
// It is the memory the kernel read at boot, not a copy, so every caller gets a handle to the same
// pageset. The handle therefore lacks kWrite and kAlloc: a writable mapping would change what every
// other reader sees, and every page already exists.
SystemCall SystemCallError pagesetBootArchive(PagesetHandle *pageset, size_t *size);

// Returns the boot device table described by <desktop/device_table.h>.
// `size` is page-rounded; the blob header gives its actual length. The shared handle
// has neither kWrite nor kAlloc. kNotFound means the machine supplied no table.
SystemCall SystemCallError pagesetDeviceTable(PagesetHandle *pageset, size_t *size);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>

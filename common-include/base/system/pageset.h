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

// Creates a pageset, which is a container of memory pages that can be shared and mapped.
//
// The operating system may round the specified size up. On return, pageset will contain a handle to
// the container. A pageset is not mapped anywhere and so has no address until vmarMap places it in
// a virtual memory address range.
//
// A new pageset is empty. Nothing in it is allocated until pagesetAlloc says which pages, and an
// allocated page is produced the first time something touches it through a mapping, so a pageset
// larger than the memory that ends up in it costs only what it takes to describe.
SystemCall SystemCallError pagesetCreate(size_t size, PagesetHandle *pageset);

// Allocates pages within a pageset.
//
// The offset must be a multiple of the page size and the operating system may round the size up.
// The entire range must lie within the pageset.
//
// A page is produced when it is first touched through a mapping rather than here, so a range larger
// than the memory that ends up in it costs nothing until it is used. A page that is already
// allocated is left as it is, which is what makes allocating over what is already allocated free of
// charge, and is also why this says nothing about which pages within the range it produced.
//
// If any part of the operation fails, the entire call fails and the pageset remains unchanged.
SystemCall SystemCallError pagesetAlloc(PagesetHandle pageset, size_t offset, size_t size);

// Grows a pageset to a page-rounded size; shrinking and resizing fixed ranges are refused.
// Requires kAlloc. New anonymous offsets are unclaimed; new pager offsets are claimed
// and empty. Existing mappings retain their bounds and must be remapped to reach growth.
SystemCall SystemCallError pagesetResize(PagesetHandle pageset, size_t size);

// Marks anonymous pages volatile, allowing the kernel to reclaim reconstructible contents.
// Dropped pages read as zeroes on subsequent access. When restoring nonvolatile state,
// retained is nonzero only if no pages were dropped; otherwise rebuild the cached contents.
// Applies to the whole pageset. Pager-backed and fixed pagesets return kInvalid.
SystemCall SystemCallError pagesetSetVolatile(PagesetHandle pageset, long isVolatile,
                                              long *retained);

// Wraps a page-aligned physical range without owning its backing memory. Size rounds up.
// Requires kCreatePhysicalPageset; invalid handles return kBadFile, missing rights kAccess.
SystemCall SystemCallError pagesetCreatePhysical(SystemHandle system, uintptr_t address,
                                                 size_t size, PagesetHandle *pageset);

// Wraps a physical range whose mappings must use exactly `cacheAttributes`. This is the bounded
// view a driver lends for a device aperture: callers cannot create an alias with another cache
// mode. Requires kCreatePhysicalPageset.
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

// The archive the system booted from, which is where the first program's own image came from.
//
// On return, pageset will contain a handle to a pageset over it and size will contain its extent,
// rounded up to whole pages. tools/mkbootarchive.py writes the format and
// <desktop/boot_archive.h> reads it.
//
// It is the same memory the kernel read at boot rather than a copy, so every caller gets a handle
// to one pageset. The handle therefore carries neither kWrite nor kAlloc: a writable mapping would
// change what every other reader sees, and there is nothing to allocate into a pageset whose pages
// all exist already.
SystemCall SystemCallError pagesetBootArchive(PagesetHandle *pageset, size_t *size);

// Returns the boot device table described by <desktop/device_table.h>.
// `size` is page-rounded; the blob header gives its actual length. The shared handle
// has neither kWrite nor kAlloc. kNotFound means the machine supplied no table.
SystemCall SystemCallError pagesetDeviceTable(PagesetHandle *pageset, size_t *size);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>

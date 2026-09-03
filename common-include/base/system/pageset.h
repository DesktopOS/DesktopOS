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

// Creates a pageset over memory that is already at a physical address.
//
// The address must be page-aligned and the operating system may round the size up. Every page of it
// exists from the start, so pagesetAlloc has nothing to do to one of these, and none of them is
// freed when the last mapping goes away: the memory was not the operating system's to begin with.
//
// This says nothing about what is at that address, so it is not a call an ordinary program may
// make. `system` must name the System object and carry kCreatePhysicalPageset. An invalid or
// wrong-kind handle is kBadFile; a handle without the right is kAccess.
// Grows a pageset, which is what a file that grew needs. `size` is rounded up to whole pages and
// must not be smaller than what the pageset already has: a mapping keeps the window it was given,
// so pages that went would become addresses inside it that no longer resolve. The handle must carry
// kAlloc, and a pageset over memory that was already at an address cannot be resized at all.
//
// New pages arrive in the state a new pageset's do -- unclaimed for one the kernel fills, claimed
// and empty for one a pager fills. Existing mappings keep their extent; reaching the new pages
// means mapping again.
SystemCall SystemCallError pagesetResize(PagesetHandle pageset, size_t size);

// Offers the pageset's memory to the system, or takes the offer back, and says whether everything
// it held is still there.
//
// While it is offered, the system may drop any of these pages to answer somebody else, and a page
// that was dropped reads as zeroes again the next time it is touched. So this is for memory a
// program can rebuild and would rather not: a decoded image, a scaled bitmap, a parsed index. What
// it is not for is memory a program needs, because nothing warns it before a page goes.
//
// `retained` is written on the way back to being ordinary memory, and is nonzero when nothing was
// dropped for the whole time the offer stood. Zero means the contents are gone and what is there
// now is zeroes -- there is nothing in the memory itself that would have said so, which is why this
// is the only way to ask.
//
// Whole pageset rather than a range of it. A half-purged cache is no more useful than an empty one,
// and a program with several things to cache has several pagesets.
//
// Only memory the kernel produces itself can be offered. A pageset a pager fills is already the
// system's to drop, and one over memory that was already at an address was never the kernel's, so
// both are refused with kInvalid.
SystemCall SystemCallError pagesetSetVolatile(PagesetHandle pageset, long isVolatile,
                                              long *retained);

SystemCall SystemCallError pagesetCreatePhysical(SystemHandle system, uintptr_t address,
                                                 size_t size, PagesetHandle *pageset);

// Creates a pageset over pages the operating system allocates as one contiguous block, and says
// where that block is.
//
// The size is rounded up to whole pages and then to the next block the allocator can hand out in
// one piece, so the pages are aligned to their own extent. On return, pageset will contain a handle
// to the container and address the physical address of its first page. A request larger than the
// allocator's largest block is kOutOfBounds.
//
// `addressLimit` is the highest physical address the pages may occupy, for a device that cannot
// address all of memory. Zero asks for no bound.
//
// This exists for devices, and is the only call that says where memory is. A device reads and
// writes by physical address and there is nothing on either architecture to translate one, so a
// buffer a device is pointed at has to be contiguous and its address has to be knowable. That is
// also why it is not a call an ordinary program may make: `system` must name the System object and
// carry kCreateContiguousPageset. An invalid or wrong-kind handle is kBadFile; a handle without the
// right is kAccess.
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

// What the kernel found on this machine, as <desktop/device_table.h> describes it.
//
// On return, pageset will contain a handle to a pageset over the table and size will contain its
// extent, rounded up to whole pages. How much of that is table rather than the padding at the end
// of the last page is in the blob's own header, which is what the reader goes by.
//
// kNotFound on a machine whose startup builds no table, which is a thing that is missing rather
// than a request that was wrong -- and is not the same answer as a table describing no devices.
//
// The handle carries neither kWrite nor kAlloc, for the reason the boot archive's does not: every
// caller gets a handle to the one pageset, so a writable mapping would change what every other
// reader sees, and there is nothing to allocate into a pageset whose pages all exist already.
SystemCall SystemCallError pagesetDeviceTable(PagesetHandle *pageset, size_t *size);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>

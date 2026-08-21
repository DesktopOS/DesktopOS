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
// make. Until there is something to check a caller against, the only one permitted is the process
// the system started with, and everything else is refused with kAccess.
SystemCall SystemCallError pagesetCreatePhysical(uintptr_t address, size_t size,
                                                 PagesetHandle *pageset);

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

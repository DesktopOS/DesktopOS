/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Userspace pager system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// Creates a pager whose requests are delivered to `port`. The port handle must carry kSend.
// Destroying the last pager handle detaches every pageset it created and wakes their faulters.
SystemCall SystemCallError pagerCreate(PortHandle port, PagerHandle *pager);

// Creates a pageset whose pages are supplied by `pager`. Every offset exists logically, but
// consumes no physical memory until it is supplied. Missing pages produce kPager/kRead packets
// carrying `key` and their pageset offset.
//
// The handle carries every right, because the pager owns what it made: it is what duplicates a
// weaker handle for whoever it hands the pages to, and a file system that will not allow writing
// hands out one without kWrite.
SystemCall SystemCallError pagerCreatePageset(PagerHandle pager, uintptr_t key, size_t size,
                                              PagesetHandle *pageset);

// Copies a page-aligned range from an allocated anonymous pageset into missing pages of a
// pager-backed pageset. The source remains unchanged. Installing the range wakes every faulter
// waiting on it, and supplying more than was requested is allowed for readahead.
SystemCall SystemCallError pagerSupplyPages(PagerHandle pager, PagesetHandle target,
                                            size_t targetOffset, PagesetHandle source,
                                            size_t sourceOffset, size_t size);

// Permanently fails missing pages in a pager-backed pageset and wakes their faulters. `error` must
// name a non-success SystemCallError and is retained for diagnostics and later accesses.
SystemCall SystemCallError pagerFailPages(PagerHandle pager, PagesetHandle target, size_t offset,
                                          size_t size, long error);

// Says the pager has found somewhere for the bytes of a page-aligned range to go, so that writes to
// it may proceed. Every write waiting on the range wakes, and the pages become writable in the
// mappings that ask for them again.
//
// The answer to a kPager/kWrite packet. Pages of the range that went away between the request and
// this are skipped: what comes back in their place asks again.
SystemCall SystemCallError pagerAllowWrites(PagerHandle pager, PagesetHandle target, size_t offset,
                                            size_t size);

// And that it has not -- a volume with no room left, or one that may not be written at all. Every
// write waiting on the range wakes with `error`, which must name a non-success SystemCallError.
//
// Nothing is retained. A refusal is the answer to one request rather than a property of the page,
// so a later write asks again; a volume that is full now may not be later.
SystemCall SystemCallError pagerRefuseWrites(PagerHandle pager, PagesetHandle target, size_t offset,
                                             size_t size, long error);

// Moves the contents of every dirty page of a page-aligned range into the front of `into`, and
// answers with a bit per page saying which ones were copied. At most 64 pages at a time, which is
// what the answer can describe.
//
// The mirror of pagerSupplyPages, and the whole of writeback as far as the kernel is concerned:
// what comes back is bytes in a buffer the pager already owns, which is what a block driver can be
// pointed at. The pages stay where they are and stay readable.
//
// Into the front of the buffer rather than anywhere in it, unlike supply -- there is no seventh
// argument register, and a pager collecting into a staging buffer it has just taken has no use for
// an offset it would always pass zero for.
//
// A collected page is left clean and unbacked, so the next write to it faults and asks again. That
// is what makes what a pager has granted and not yet collected exactly what may be dirty.
SystemCall SystemCallError pagerCollectPages(PagerHandle pager, PagesetHandle source,
                                             size_t sourceOffset, PagesetHandle into, size_t size,
                                             uint64_t *dirty);

// Throws away what a page-aligned range of a pageset holds, so that the next thing to touch it asks
// for the range again.
//
// What a file that got shorter needs: a length is the pager's to say and the pages are the
// kernel's, so a file cut short and grown again would otherwise read back what it held before.
// Dirty pages go with the rest -- the bytes belong to a part of the file that no longer exists, and
// writing them back would be writing them where they no longer belong.
SystemCall SystemCallError pagerDiscardPages(PagerHandle pager, PagesetHandle target, size_t offset,
                                             size_t size);

// Stops requests for one pageset. Supplied pages remain readable, missing pages fail, blocked
// faulters wake, and one final kComplete packet is queued for its key.
SystemCall SystemCallError pagerDetachPageset(PagerHandle pager, PagesetHandle target);
} // namespace desktop::base

#include <base/system/calls.h>

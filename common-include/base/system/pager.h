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

// Creates an immutable pageset whose pages are supplied by `pager`. Every offset exists logically,
// but consumes no physical memory until it is supplied. Missing pages produce kPager/kRead packets
// carrying `key` and their pageset offset.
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

// Stops requests for one pageset. Supplied pages remain readable, missing pages fail, blocked
// faulters wake, and one final kComplete packet is queued for its key.
SystemCall SystemCallError pagerDetachPageset(PagerHandle pager, PagesetHandle target);
} // namespace desktop::base

#include <base/system/calls.h>

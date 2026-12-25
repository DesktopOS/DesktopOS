/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// The handle has every right but kRevoke, since the pager owns the pageset and duplicates weaker
// handles for whoever it gives the pages to; a file system for a read-only volume gives out handles
// without kWrite. A pager-backed pageset is never revocable: its pager can fail pages instead.
//
// It also carries PagesetRights::kPager, so it does not hold the pageset in use. The pageset raises
// kSignalUnused while nothing else does: no handle without kPager, whether in a table or in a
// message, and no reservation that has mapped it. A reservation counts until it is destroyed, even
// once nothing in it maps the pageset any longer. A file system watches the signal to learn when a
// removed file's storage can be freed.
SystemCall SystemCallError pagerCreatePageset(PagerHandle pager, uintptr_t key, size_t size,
                                              PagesetHandle *pageset);

// Moves a page-aligned range of frames from an anonymous pageset into missing pages of a
// pager-backed pageset. Nothing is copied: afterward the source pages moved read as zeroes,
// produced again on their next access. A source page allocated but never touched is produced first,
// so an untouched buffer supplies zeroes; the source range must be allocated. Installing the range
// wakes every faulter waiting on it, and supplying more than was requested is allowed for
// readahead.
//
// Target pages already present are skipped, so a read-ahead overlapping pages a fault had meanwhile
// installs the rest. A skipped page's source page usually keeps its contents, but one
// answered while the call ran is emptied anyway.
//
// The source handle must carry kRead and kWrite, since emptying the range changes what every holder
// of the source reads; kAccessDenied otherwise. A source that is the target or is not anonymous is
// kInvalid.
SystemCall SystemCallError pagerSupplyPages(PagerHandle pager, PagesetHandle target,
                                            size_t targetOffset, PagesetHandle source,
                                            size_t sourceOffset, size_t size);

// Answers the requests outstanding for a page-aligned range with `error`, which must not be
// success: each access waiting for a missing page there fails with it, as
// ExceptionReport::pagerError says for one through a mapping. Pages already present are left as
// they are.
//
// Nothing is recorded on the pages: the failure answers the requests made so far, and the next
// access asks again, since a server that did not answer may, and a disk may read on another try.
SystemCall SystemCallError pagerFailPages(PagerHandle pager, PagesetHandle target, size_t offset,
                                          size_t size, SystemCallError error);

// Gives up the requests outstanding for a page-aligned range without answering them. Accesses
// waiting there make requests of their own, and pages nothing waits for are asked for when next
// used.
//
// For a pager that could not supply a run it was asked for and found out only what some of its
// pages hold. It must have answered the page the request names as `fault`, or the access that
// waits for it asks for the same run again without end.
SystemCall SystemCallError pagerReleasePages(PagerHandle pager, PagesetHandle target, size_t offset,
                                             size_t size);

// Grants write permission for a page-aligned range once the pager has allocated space for it.
// Writers waiting on the range wake, and the pages become writable in mappings that fault on them
// again.
//
// The answer to a kPager/kWrite packet. Pages dropped between the request and this are skipped;
// they will ask again when they return.
SystemCall SystemCallError pagerAllowWrites(PagerHandle pager, PagesetHandle target, size_t offset,
                                            size_t size);

// Refuses write permission, for a full or read-only volume. Writers waiting on the range wake with
// `error`, which must not be success.
//
// Nothing is recorded on the pages: the refusal answers one request, and a full volume may have
// space later.
SystemCall SystemCallError pagerRefuseWrites(PagerHandle pager, PagesetHandle target, size_t offset,
                                             size_t size, SystemCallError error);

// Withdraws write permission from a page-aligned range's clean pages, so their next write sends a
// kPager/kWrite packet again. Dirty pages keep it until collected, and pages with a write request
// outstanding are left to its answer.
//
// For a pager that stops recording a grant without collecting the pages under it, as a file system
// does for the page a file's old length ended in when the length changes.
SystemCall SystemCallError pagerRevokeWrites(PagerHandle pager, PagesetHandle target, size_t offset,
                                             size_t size);

// Copies dirty pages from a page-aligned range into the front of `into` and returns
// a bitmask of copied pages. A request covers at most 64 pages.
// Source pages remain readable but become clean and unbacked; their next write
// faults to obtain a new pager grant.
//
// A call that fails once it has begun, as with kNoMemory when a page of `into`
// cannot be had, sets `dirty` too: it names the pages copied before the failure,
// which are clean now, and the rest are dirty still, under the grants they had.
SystemCall SystemCallError pagerCollectPages(PagerHandle pager, PagesetHandle source,
                                             size_t sourceOffset, PagesetHandle into, size_t size,
                                             uint64_t *dirty);

// Discards a page-aligned range's contents so the next access requests them again.
//
// Used when a file is truncated: the pager tracks the length but the kernel holds the pages, so a
// file truncated and grown again would otherwise read back its old contents. Dirty pages are
// discarded too, since they belong to a part of the file that no longer exists.
SystemCall SystemCallError pagerDiscardPages(PagerHandle pager, PagesetHandle target, size_t offset,
                                             size_t size);

// Stops requests for one pageset. Supplied pages remain readable, missing pages fail, blocked
// faulters wake, and one final kComplete packet is queued for its key. kAlready if the pageset was
// already detached.
SystemCall SystemCallError pagerDetachPageset(PagerHandle pager, PagesetHandle target);
} // namespace desktop::base

#include <base/system/pager.calls.h>

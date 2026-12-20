/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pageset system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <desktop/types.h>
#include <stddef.h>
#include <stdint.h>

// In desktop rather than desktop::base, as the handle types are: the generated kernel handlers in
// desktop::kernel::syscall would not find names in desktop::base.
namespace desktop {

// A creation option, and a flag PagesetInfo reports: the pageset can be revoked (pagesetRevoke).
//
// Only a pageset created with this option ever has a handle carrying kRevoke; without it the
// creator's handle has every other right. So a pageset reported without this flag can never be
// revoked by anyone, which is what a process mapping memory another process sent it needs to know:
// revoking removes the mapping, and the next access faults.
inline constexpr uint32_t kPagesetRevocable = 1u << 0;

// Flags PagesetInfo reports besides kPagesetRevocable.

// pagesetResize can grow it: an anonymous or pager-backed pageset, not a fixed one.
inline constexpr uint32_t kPagesetResizable = 1u << 1;

// pagesetRevoke has been called on it, so every access faults.
inline constexpr uint32_t kPagesetRevoked = 1u << 2;

// Offered to the kernel with pagesetSetVolatile, so its pages may be dropped and read as zeroes.
inline constexpr uint32_t kPagesetVolatile = 1u << 3;

// Mappings must use the cache mode PagesetInfo::cache names (pagesetCreateView).
inline constexpr uint32_t kPagesetCacheFixed = 1u << 4;

// How deep views nest: a view of a pageset that is not one is one deep, and pagesetCreateView
// refuses a source already this deep.
inline constexpr unsigned kPagesetViewDepth = 4;

// Where a pageset's pages come from when one is first touched.
enum class PagesetSource : uint32_t {
  // The kernel produces zeroed pages, as pagesetCreate's are, and may compress them under memory
  // pressure.
  kAnonymous,

  // Every page present from creation and never moved or reclaimed: pagesetCreatePhysical,
  // pagesetCreateView, deviceAllocate, the boot archive and the device table.
  kPhysical,

  // A user-mode pager (pagerCreatePageset), which may answer late or fail a page, so an access can
  // wait on another process or fault. This is what files are.
  kPager
};

// What objectInfo reports about a pageset beyond what every object has.
//
// Leaves out where the memory is: a physical address is only for a holder of the system right that
// created it, which received the address then.
struct PagesetInfo {
  // In bytes, a whole number of pages. A resizable pageset may grow after this is read; it never
  // shrinks.
  uint64_t size;

  PagesetSource source;

  // kPagesetRevocable, kPagesetResizable, kPagesetRevoked, kPagesetVolatile and kPagesetCacheFixed.
  uint32_t flags;

  // The only cache mode a mapping may use, with kPagesetCacheFixed; kWriteBack otherwise, though
  // other modes may then be requested too.
  MemoryCache cache;
  uint32_t reserved;

  // The pages an anonymous pageset holds in memory, and those it holds compressed. The rest of its
  // size cost nothing so far. Zero for any other source, and for a handle without kRead, which may
  // not ask which pages hold anything either (pagesetPresence). Out of date as soon as they are
  // read: a page can be touched, compressed or discarded at any time.
  uint64_t residentPages;
  uint64_t compressedPages;
};
} // namespace desktop

namespace desktop::base {

// Creates a pageset, a container of memory pages that can be shared and mapped.
//
// The size may be rounded up. On return, `pageset` holds a handle to it with every right, less
// kRevoke unless `options` has kPagesetRevocable, its only option; anything else is kInvalid. A
// pageset has no address until vmarMap maps it.
//
// A new pageset is empty: pages are allocated by pagesetAlloc and produced on first touch through a
// mapping, so a pageset of any size costs only its description until used. See "Pageset slot
// tables" in kernel/memory/memory.md.
//
// Its pages are charged to the calling process, whichever process maps or touches them, as are
// those deviceAllocate makes: they count in its ProcessMemoryInfo::pagesetPages and
// against its page limit. See "Pageset charges" in kernel/memory/memory.md.
SystemCall SystemCallError pagesetCreate(size_t size, uint32_t options, PagesetHandle *pageset);

// Allocates pages within a pageset.
//
// The offset must be page aligned and the size may be rounded up. The whole range must be within
// the pageset.
//
// Pages are produced on first touch through a mapping, not here, so a range of any length costs at
// most a few pages of kernel memory until used, and kNoMemory if those cannot be had. Already
// allocated pages are left alone, so reallocating is free, and the call does not report which pages
// it produced.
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

// Says which pages of a range hold anything, producing none: bit i of `bits`, 64 to a word and the
// lowest first, is set if the page `i` pages past `offset` is in memory or compressed, and clear if
// it was never touched, was discarded, or is a pager's page not supplied or reclaimed since. For a
// program that copies out a pageset's contents, such as a monitor saving a guest's memory, without
// producing every page it never used.
//
// `offset` must be page aligned and `size` may be rounded up; the range must be within the pageset
// (kOutOfBounds otherwise). `bits` has a bit for each page, in whole words. Requires kRead.
// kInvalid for a pageset over physical memory, every page of which is present.
SystemCall SystemCallError pagesetPresence(PagesetHandle pageset, size_t offset, size_t size,
                                           uint64_t *bits);

// Copies `size` bytes from `buffer` into a pageset at `offset`, as stores through a writable
// mapping of it would, and sets `size` to how many were copied. A page a pager has not supplied is
// asked for, and so is permission to write one it has not granted, and each is waited for, as a
// store's fault would be: by a thread serving a pager too, which writing to its own pageset waits
// for itself, as its store would. Where a store would fault, the copy stops and the call returns
// why, with `size` saying how far it got: the pager's refusal of the page (a file system refuses
// one past the file's end with kOutOfBounds, and kNoMemory for a full volume), kOutOfBounds for a
// range past the pageset's end or a page it does not claim, kFault for a buffer the caller cannot
// read, and kCanceled once the pageset is revoked or its pager gone.
//
// This is how the C library writes a file, rather than with a memcpy through its mapping: another
// description can shorten the file between allocating a range and storing into it, and a store the
// file system then refuses would end the process. See services/files.md.
//
// Requires kWrite. kBusy while a reservation shows the pageset as part of a program's image, since
// a running program's code never changes (kernel/memory/memory.md#images), and kInvalid for memory
// the kernel's direct map does not cover, such as device registers.
SystemCall SystemCallError pagesetWrite(PagesetHandle pageset, size_t offset, const void *buffer,
                                        size_t *size);

// Makes `payer` pay for the pageset's memory from now on, in place of the calling process: its
// pages, wherever they are mapped, count in the payer's pagesetPages and against its page limit.
// For a service holding memory on a client's behalf, such as a window buffer or a new process's
// data. See "Pageset charges" in kernel/memory/memory.md.
//
// If the payer ends while nothing maps the pageset, the charge comes back to the calling process if
// it is still running.
//
// Only the process paying for the pageset may pass it on (kAccessDenied otherwise), and only to a
// process whose handle carries kCharge (kAccessDenied). kInvalid for a pageset that is not charged
// to anyone because it holds no allocated memory: physical and pager-backed pagesets. kPeerClosed
// for a payer that has exited. Needs no right on the pageset, since paying for it is the authority.
SystemCall SystemCallError pagesetCharge(PagesetHandle pageset, ProcessHandle payer);

// Marks anonymous pages volatile, allowing the kernel to reclaim reconstructible contents.
// Dropped pages read as zeroes on subsequent access. When restoring nonvolatile state,
// retained is true only if no pages were dropped; otherwise rebuild the cached contents.
// Applies to the whole pageset. Pager-backed and fixed pagesets return kInvalid.
SystemCall SystemCallError pagesetSetVolatile(PagesetHandle pageset, bool isVolatile,
                                              bool *retained);

// Wraps a page-aligned physical range without owning its backing memory. Size rounds up.
// Requires kCreatePhysicalPageset; invalid handles return kBadFile, missing rights kAccessDenied. A
// range containing memory the kernel uses also returns kAccessDenied: the right covers device
// memory, memory firmware keeps, and RAM disks, not memory the kernel's allocator manages, what the
// kernel reserved for itself at boot, such as its own image, or the firmware's runtime services,
// which a panic calls. So does one reaching the registers of an IOMMU the kernel drives, through
// which a holder could turn translation off. `options` is as for pagesetCreate.
SystemCall SystemCallError pagesetCreatePhysical(SystemHandle system, uintptr_t address,
                                                 size_t size, uint32_t options,
                                                 PagesetHandle *pageset);

// Creates a pageset over part of `source`, whose mappings must use exactly `cache`: how a driver
// lends part of a register window or aperture it holds, such as a GPU's host-visible memory,
// without authority over physical memory.
//
// `source` must be a pageset over a physical range (pagesetCreatePhysical and its views, as the
// Device Manager gives drivers their registers), and the range `offset` (page-aligned) and `size`
// must lie within it: kInvalid for another kind of pageset, a revoked one, one kPagesetViewDepth
// views deep or a misaligned offset, and kOutOfBounds past its end. A source that is itself fixed
// to one cache mode only gives views with that mode (kInvalid otherwise). The view carries the
// source handle's kRead, kWrite and kExecute, which a view needs kRead of to be made at all
// (kAccessDenied), and every other right as pagesetCreate's handle does. `options` is as for
// pagesetCreate; a view lent to another process is usually revocable, so the range can be
// reassigned.
//
// Revoking the source revokes the view too, and the views made of it, so a process lent a
// revocable view cannot keep the range past its lender's pagesetRevoke by making one of its own.
SystemCall SystemCallError pagesetCreateView(PagesetHandle source, size_t offset, size_t size,
                                             MemoryCache cache, uint32_t options,
                                             PagesetHandle *view);

// Permanently removes a pageset, and every view made of it (pagesetCreateView), from every address
// space before returning. Existing and future accesses fail, even through duplicated handles.
// Requires kRevoke on the pageset, which only a pageset created with kPagesetRevocable has.
SystemCall SystemCallError pagesetRevoke(PagesetHandle pageset);

// Returns the archive the system booted from, which contains the first program's image.
//
// On return, `pageset` holds a handle to a pageset over it. objectInfo gives its size, rounded up
// to whole pages. tools/mkbootarchive.py writes the format and <desktop/boot_archive.h> reads it.
//
// It is the memory the kernel read at boot, not a copy, so every caller gets a handle to the same
// pageset. The handle therefore lacks kWrite and kAlloc: a writable mapping would change what every
// other reader sees, and every page already exists.
SystemCall SystemCallError pagesetBootArchive(PagesetHandle *pageset);

// Returns the boot device table described by <desktop/device_table.h>. The pageset's size, from
// objectInfo, is page-rounded; the blob header gives its actual length. The shared handle has
// neither kWrite nor kAlloc. kNotFound means the machine supplied no table.
SystemCall SystemCallError pagesetDeviceTable(PagesetHandle *pageset);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/pageset.calls.h>

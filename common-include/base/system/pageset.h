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

// Mappings must use the cache mode PagesetInfo::cache names (pagesetCreatePhysicalView).
inline constexpr uint32_t kPagesetCacheFixed = 1u << 4;

// Where a pageset's pages come from when one is first touched.
enum class PagesetSource : uint32_t {
  // The kernel produces zeroed pages, as pagesetCreate's are, and may compress them under memory
  // pressure.
  kAnonymous,

  // Every page present from creation and never moved or reclaimed: pagesetCreatePhysical,
  // pagesetCreatePhysicalView, pagesetCreateContiguous, pagesetCreateScatter, deviceAllocate, the
  // boot archive and the device table.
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
// mapping, so an oversized pageset only costs its description.
//
// Its pages are charged to the calling process, whichever process maps or touches them, as are
// those of contiguous and scatter pagesets: they count in its ProcessMemoryInfo::pagesetPages and
// against its page limit. See "Pageset charges" in kernel/memory/memory.md.
SystemCall SystemCallError pagesetCreate(size_t size, uint32_t options, PagesetHandle *pageset);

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

// Makes `payer` pay for the pageset's memory from now on, in place of the calling process: its
// pages, wherever they are mapped, count in the payer's pagesetPages and against its page limit.
// For a service holding memory on a client's behalf, such as a window buffer or a new process's
// data. See "Pageset charges" in kernel/memory/memory.md.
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
// range containing memory the kernel's allocator manages also returns kAccessDenied: the right
// covers device memory, memory firmware keeps, and pages reserved at boot, not RAM the kernel hands
// out. `options` is as for pagesetCreate.
SystemCall SystemCallError pagesetCreatePhysical(SystemHandle system, uintptr_t address,
                                                 size_t size, uint32_t options,
                                                 PagesetHandle *pageset);

// Wraps a physical range whose mappings must use exactly `cache`. This is the bounded
// view a driver lends for a device aperture: callers cannot create an alias with another cache
// mode. Requires kCreatePhysicalPageset, and refuses allocatable memory as pagesetCreatePhysical
// does. `options` is as for pagesetCreate; a view lent to another process is usually revocable, so
// the range can be reassigned.
SystemCall SystemCallError pagesetCreatePhysicalView(SystemHandle system, uintptr_t address,
                                                     size_t size, MemoryCache cache,
                                                     uint32_t options, PagesetHandle *pageset);

// Creates a pageset over part of `source`, whose mappings must use exactly `cache`: how a driver
// lends part of a register window or aperture it holds, such as a GPU's host-visible memory,
// without authority over physical memory. Like pagesetCreatePhysicalView, but bounded by a pageset
// rather than an address.
//
// `source` must be a pageset over a physical range (pagesetCreatePhysical and its views, as the
// Device Manager gives drivers their registers), and the range `offset` (page-aligned) and `size`
// must lie within it: kInvalid for another kind of pageset, a revoked one or a misaligned offset,
// and kOutOfBounds past its end. A source that is itself fixed to one cache mode only gives views
// with that mode (kInvalid otherwise). The view carries the source handle's kRead, kWrite and
// kExecute, which a view needs kRead of to be made at all (kAccessDenied), and every other right
// as pagesetCreate's handle does. `options` is as for pagesetCreate; a view lent to another
// process is usually revocable, so the range can be reassigned.
SystemCall SystemCallError pagesetCreateView(PagesetHandle source, size_t offset, size_t size,
                                             MemoryCache cache, uint32_t options,
                                             PagesetHandle *view);

// Permanently removes a pageset from every address space. Existing and future accesses fail, even
// through duplicated handles. Requires kRevoke on the pageset, which only a pageset created with
// kPagesetRevocable has.
SystemCall SystemCallError pagesetRevoke(PagesetHandle pageset);

// Allocates a resident, physically contiguous pageset and returns its base address.
// Size rounds to an allocator block aligned to its extent; oversized requests return
// kOutOfBounds. addressLimit restricts physical addresses, with zero meaning unbounded.
// Requires kCreateContiguousPageset on system. Invalid/wrong-kind handles return kBadFile;
// missing rights return kAccessDenied. `options` is as for pagesetCreate.
SystemCall SystemCallError pagesetCreateContiguous(SystemHandle system, size_t size,
                                                   uintptr_t addressLimit, uint32_t options,
                                                   PagesetHandle *pageset, uintptr_t *address);

// Creates a pageset over individually allocated physical pages, and reports where each page is.
//
// The size is rounded up to whole pages. `addresses` must have room for one uintptr_t per rounded
// page, in pageset-offset order. Every page exists and is zeroed before the call returns, and the
// pageset owns them until its last reference goes away. The kernel orders the pages by physical
// address, so adjacent frames can be combined into scatter/gather runs by a device driver.
//
// `addressLimit` has the same meaning it does for pagesetCreateContiguous. This call reveals the
// physical location of memory and therefore requires kCreateScatterPageset on `system`. `options`
// is as for pagesetCreate.
SystemCall SystemCallError pagesetCreateScatter(SystemHandle system, size_t size,
                                                uintptr_t addressLimit, uint32_t options,
                                                PagesetHandle *pageset, uintptr_t *addresses);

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

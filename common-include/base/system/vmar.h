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

// vmarAlloc's options, which apply to a requested start. Without either, existing local memory in
// the range is kept and anything else in the way is refused, which is what a loader placing
// segments that share pages needs.
//
// kVmarReplace: whatever already occupies the range is released and the whole range becomes new
// anonymous memory, in one step, so the addresses are never free for another thread to take. This
// is mmap's MAP_FIXED.
inline constexpr uint32_t kVmarReplace = 1u << 0;

// kVmarExclusive: the range must be entirely free, and anything in it is kExists. This is a hint
// to mmap, which must never return memory already in use.
inline constexpr uint32_t kVmarExclusive = 1u << 1;

// vmarMap's option. kVmarImage: the mapping shows part of a program's image, as the Loader places
// every segment it maps from a file, so the pageset is not to change while it does. Nothing may map
// a pageset writable while an image mapping shows it, nor make an image mapping of one something
// maps writable: either is kBusy. The handle to the reservation needs kExecute, so only a process
// that may place code can keep a pageset from being written. See kernel/memory/memory.md#images.
inline constexpr uint32_t kVmarImage = 1u << 2;

// The arguments to vmarAlloc. A struct in memory because the call needs more arguments than there
// are argument registers, as vmarMap's does.
struct VmarAllocRequest {
  VmarHandle vmar;

  // A page-aligned address, or zero to let the kernel choose one.
  uintptr_t requestedStart;
  size_t size;

  // The protection the memory starts with, and the most vmarProtect may ever give it for reading
  // and writing, which must include the first's. Execute is not part of the ceiling unless it is
  // kNoAccess: whether anonymous memory may become executable is decided by the handle vmarProtect
  // is called through. A kNoAccess ceiling is a guard that can never be opened.
  MemoryPermissions protection;
  MemoryPermissions maximumProtection;

  // A power of two no smaller than a page that the chosen address is a multiple of, or zero for a
  // page. A requested start must be a multiple of it too.
  size_t alignment;

  // kVmarReplace, kVmarExclusive or zero.
  uint32_t options;
};

// The arguments to vmarMap, for the same reason.
struct VmarMapRequest {
  VmarHandle vmar;
  uintptr_t requestedStart;
  size_t size;

  // The protection the mapping starts with, and the most vmarProtect may ever give it, which must
  // include the first. Unlike vmarAlloc's, the ceiling includes execute: a pageset's pages are
  // executable only if mapped so.
  MemoryPermissions protection;
  MemoryPermissions maximumProtection;
  MemoryCache cache;
  PagesetHandle pageset;
  size_t pagesetOffset;

  // kVmarImage or zero.
  uint32_t options;
};

// The most of a label vmarLabel keeps, counting the terminator.
inline constexpr size_t kVmarLabelLength = 64;

// The bottom of every address space's arena, and so the lowest address any reservation can have.
// Nothing below it is ever mapped: not the low 4 GB, so a 32-bit value mistaken for a pointer
// faults, which V8 requires of the bottom of the address space before it relies on that, nor the
// 64 KB after it, so such a value plus a structure offset or array index faults too. A V8 platform
// reports this as the zero segment's size. See kernel/memory/large-reservations-proposal.md.
inline constexpr uintptr_t kUserArenaStart = 0x100010000;

// The upper half of user space, which the kernel's automatic placement leaves alone while the lower
// half has room. Reservations made at a named address go anywhere in the arena, and the Loader
// places programs and libraries here, so an object a process opens later finds its addresses free.
// It ends a page short of the 128 TB lower half, a page no process can map.
// See library/address-randomization.md.
inline constexpr uintptr_t kUserImageStart = 0x400000000000;
inline constexpr uintptr_t kUserImageLimit = 0x7ffffffff000;
} // namespace desktop

namespace desktop::base {

// Reserves a VMAR in an address space. Size may be rounded up; start is a page-aligned
// requested address or zero for automatic placement. On success start and vmar receive
// the selected range. Occupied requested addresses return kExists; addresses outside the
// arena return kOutOfBounds. Explicit placement never silently selects another address.
// Automatic placements leave a page gap between reservations. Closing the last VMAR handle
// releases its mappings and returns the range to the address space.
//
// Automatic placement starts at a random page chosen for each address space when it is created
// (the same page for every process with the boot option aslr=0): it takes the lowest address with
// room at or above that page and below kUserImageStart, then the lowest below kUserImageStart, and
// only then the lowest anywhere.
//
// `alignment` is zero for a page, or a power of two no smaller than a page that the start must be
// a multiple of: automatic placement chooses such an address, and a requested start that is not
// one is kInvalid.
SystemCall SystemCallError vmarReserve(AddressSpaceHandle addressSpace, size_t size,
                                       size_t alignment, uintptr_t *start, VmarHandle *vmar);

// Allocates local memory within a VMAR. Size may be rounded up; start must be page-aligned
// and the range must fit. A zero start asks the kernel to choose an address.
//
// Unmapped pages become demand-zero allocations. Existing local allocations are unchanged.
// Read-only pageset mappings become copy-on-write; writable or non-direct-mapped pagesets
// are rejected with kInvalid. Physical pages are allocated on first touch. With kVmarReplace,
// everything in the range is released instead and the whole range is new anonymous memory.
//
// Copy-on-write is not a snapshot: changes through other mappings remain visible until the
// local page is copied on first write. Unallocated source pages produce zeroes. The source
// pageset retains its pages and other mappings are unaffected by local writes.
//
// The handle needs kAlloc and the rights for both the protection and the ceiling's reading and
// writing, so a handle with only kAlloc can make permanent guards and nothing else. A ceiling that
// does not include the protection is kInvalid. On success, start receives the selected address.
// Failure leaves the memory region unchanged.
SystemCall SystemCallError vmarAlloc(const VmarAllocRequest *request, uintptr_t *start);

// Releases a range within a VMAR.
//
// The start must be page aligned and the size may be rounded up. Anything mapped in the range is
// unmapped and the addresses return to the VMAR for reuse.
//
// Parts of the range that are already free are not an error: the C library releases memory on paths
// where it cannot know what survived.
SystemCall SystemCallError vmarFree(VmarHandle vmar, uintptr_t start, size_t size);

// Frees the pages behind a range while keeping its mappings and their protection: madvise's
// MADV_DONTNEED, and the decommit of a reservation's allocator.
//
// Anonymous pages, the copies a copy-on-write span took, and their compressed blocks are freed;
// a pageset's pages are only unmapped. The next touch of each page reads zero, or the pageset's
// page, as if newly allocated or mapped. The start must be page aligned and the size may be rounded
// up. A range with a hole is kNotFound, and changes nothing. Needs kWrite, since it replaces the
// memory's contents.
SystemCall SystemCallError vmarDecommit(VmarHandle vmar, uintptr_t start, size_t size);

// Lazily frees the pages behind a range of anonymous memory: madvise's MADV_FREE, and the reset of
// a reservation's allocator. The pages leave the process's resident, private and owned counts at
// once and are counted as lazily freed (ProcessMemoryInfo.lazyPages), but keep their contents until
// the system needs memory, when it frees them before anything else. A read sees either the old
// contents or, once the system has taken the page, zeroes. A write takes the page back with
// whatever it held, so memory reused before the system needed it costs one fault a page
// rather than a fresh page. See "Lazily freed memory" in kernel/memory/memory.md.
//
// Compressed pages in the range are freed outright. The start must be page aligned and the size may
// be rounded up. A range with a hole is kNotFound, and one with anything but anonymous memory (a
// pageset mapping, or a copy-on-write span) is kInvalid; either changes nothing. Needs kWrite,
// since the memory may come to read as zero.
SystemCall SystemCallError vmarLazyFree(VmarHandle vmar, uintptr_t start, size_t size);

// Maps a pageset into a VMAR. Start and pagesetOffset must be page-aligned; size may be
// rounded up and the range must fit. A zero start lets the kernel select an address, except in a
// guest's memory, where it is address zero; see guestCreate in guest.h.
// Unallocated pageset offsets fault on access. Mappings retain the pageset and releasing
// a mapping does not release its backing pages while other references remain.
//
// Both handles need the rights for the ceiling, maximumProtection, which must include the
// protection. A kNoAccess mapping claims the addresses and, with a ceiling above it, may be opened
// later with vmarProtect. On success start receives the selected address. Failure leaves the region
// unchanged.
//
// A pageset is never shown by an image mapping (kVmarImage) and a writable one at once: a mapping
// whose ceiling allows writing is kBusy while an image mapping shows the pageset anywhere, and an
// image mapping is kBusy while a writable one does. Copy-on-write spans never write the pageset, so
// only shared mappings count as writable. An unknown option, or kVmarImage with a ceiling that
// allows writing, is kInvalid, and kVmarImage through a reservation handle without kExecute
// kAccessDenied.
SystemCall SystemCallError vmarMap(const VmarMapRequest *request, uintptr_t *start);

// Changes protection on a fully mapped range within a VMAR. Start must be page-aligned;
// size may be rounded up. Holes return kNotFound and out-of-VMAR ranges kOutOfBounds.
// kNoAccess preserves contents and can later be restored within the mapping's ceiling: a
// pageset mapping's maximumProtection, and vmarAlloc's with execute added, unless that was
// kNoAccess. Corresponding read/write/execute handle rights are required, not kAlloc, so making
// memory executable needs kExecute (see AddressSpaceRights). Adjacent mappings may be covered;
// any validation failure leaves all unchanged.
SystemCall SystemCallError vmarProtect(VmarHandle vmar, uintptr_t start, size_t size,
                                       MemoryPermissions protection);

// Labels a reservation for the kernel's fault reports. `name` says what the reservation holds and
// `base` is the address its own addresses count from: a fault whose program counter is in the
// reservation is reported as `name`+(pc - base). The Loader labels every object it places with its
// name and load bias; see library/loader.md.
//
// A name longer than kVmarLabelLength - 1 keeps its end, and a space or control character in it is
// shown as '?'. An empty name removes the label, and kFault means the part kept could not be
// read. Requires kAlloc, since it changes what the reservation reports, and replaces any earlier
// label.
SystemCall SystemCallError vmarLabel(VmarHandle vmar, const char *name, size_t nameLength,
                                     uintptr_t base);

// Writes dirty cache lines in a user range to the point of coherency. A device or another address
// space may read the range after this returns. kFault at the first page the caller could not read,
// with the pages before it done.
SystemCall SystemCallError cacheWriteback(const void *address, size_t size);

// Discards cache lines in a user range after an external writer has finished. The caller must own
// every cache line covered by the range while this runs. Fails as cacheWriteback does.
SystemCall SystemCallError cacheInvalidate(void *address, size_t size);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/vmar.calls.h>

namespace desktop::base {

// vmarAlloc for the common case: the protection is also the ceiling, at page alignment, keeping
// whatever local memory is already in the range.
inline SystemCallError vmarAlloc(VmarHandle vmar, uintptr_t requestedStart, size_t size,
                                 MemoryPermissions protection, uintptr_t *start) {
  VmarAllocRequest request{};
  request.vmar = vmar;
  request.requestedStart = requestedStart;
  request.size = size;
  request.protection = protection;
  request.maximumProtection = protection;

  return vmarAlloc(&request, start);
}
} // namespace desktop::base

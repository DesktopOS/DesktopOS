/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Compressed page store
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <kernel/memory.h>

// Stores compressed pages that cannot be fetched again when memory is short.
//
// Anonymous memory cannot be refetched, so kernel/memory/memory.md describes it as never reclaimed.
// Compressing it in place is not swap: there is no device, no writeback and no ordering against a
// volume, and a page that does not compress is left alone. It adds a step to reclaim between the
// file cache and ending a process.
//
// This file is only the store. What to compress and when is decided in reclaim.cpp.
namespace desktop::kernel {

// 36-bit compressed-page handle, stored in PTE bits 12..47 on both architectures:
//   bit 35: all-zero page, requiring no store block
//   bits 34..6: store-page frame number
//   bits 5..0: block index within that page
// An all-zero page's handle keeps the time it was stored in bits 15..0, as a block keeps it beside
// its length. Pageset slots use the same encoding. Zero is invalid.
using CompressedHandle = uint64_t;

constexpr unsigned kCompressedHandleBits = 36;

// The end of the physical addresses a handle can name a store page at: 2 TB. Boot leaves memory
// past it unused.
constexpr physaddr_t kCompressedAddressLimit = physaddr_t{kPageSize} << 29;

// Compresses one page, read through the direct map, and returns its handle.
//
// Returns zero if the page is not stored, which is not an error: a page that does not compress well
// enough, and a store that cannot grow because memory is exhausted, both mean leave the page alone.
// Compression must never lose a page it could not store. This is also why running out of memory is
// handled here rather than thrown at a caller partway through unmapping an address space's entries.
// `incompressible`, if given, receives whether a refusal was because the page does not compress, so
// that trying it again soon would be wasted.
CompressedHandle compressPage(const void *page, bool *incompressible = nullptr);

// Writes the page into the caller's page, which must be a whole page reached through the direct
// map. The handle remains valid afterwards, since the page must be installed before the block is
// freed.
//
// A block that fails to expand means this kernel's compressor and decompressor disagree over memory
// nothing else has touched, so it panics.
void expandCompressedPage(CompressedHandle handle, void *page);

// Frees the block, once the page is somewhere else or whatever referred to it is being destroyed.
void releaseCompressedPage(CompressedHandle handle);

// Bytes a handle's block occupies (its size class, not the compressed length), or zero for a page
// held without a block.
//
// Used because the out-of-memory killer ranks processes by what ending them would free. Counting a
// compressed page as a whole frame would make a process whose memory compressed ten to one look ten
// times larger than it is.
size_t compressedBlockBytes(CompressedHandle handle);

// Pages held compressed, and pages of memory used to hold them. Their ratio shows whether
// compression is paying for itself.
uint64_t compressedPageCount();
uint64_t compressedStorePages();

// Pages stored since boot.
uint64_t compressionCount();

// Pages expanded back out of the store since boot. Like faultReclaimCount, kept because the path
// otherwise leaves no trace.
uint64_t decompressionCount();

// Of those, the pages expanded within 10 s of being stored: compressed while in use.
uint64_t quickDecompressionCount();

// Pages compressPage refused because they did not compress to half a page, since boot.
uint64_t incompressibleCount();

// Lets the store read the clock, which it needs to time how long pages stay compressed. Called once
// the clock is calibrated; pages stored before then count as never quick.
void startCompressionClock();

// The four operations a sweep performs on a page table entry, implemented per architecture.
//
// They exist instead of reusing mapUserPage because every table above these entries already exists,
// so there is nothing to build or report. Reading an entry is not here: a caller that found the
// covering reservation inspects the entry directly, as the fault path does.
//
// None of them invalidates the TLB. Only detaching needs it, and detaching is done to a run of
// pages, so the caller invalidates once for the run. The other three change one hardware-invalid
// entry to another, and neither architecture caches invalid translations.

// The first address in [from, limit) whose entry refers to something, or `limit`.
//
// Used by sweeps to walk an address space. Missing tables are skipped whole, so the cost is one
// lookup per mapped page rather than per possible address; otherwise a process with a few megabytes
// mapped 100 MB up would be walked from the bottom on every sweep.
uintptr_t nextUserPage(physaddr_t root, uintptr_t from, uintptr_t limit);

// Unmaps one page if the entry still refers to `frame`. The caller must invalidate before reading
// the page: a write to a present, writable page does not fault, so it could race the reader.
bool detachUserPage(physaddr_t root, void *address, physaddr_t frame);

// Restores a detached page that could not be stored, as it was but marked `incompressible`
// (Pte::incompressible).
//
// Rebuilt from the mapping rather than a saved entry, which is exact for the only pages a sweep
// detaches: anonymous pages and copied copy-on-write pages are both mapped with their record's
// permissions and cache, and the copied bit is carried over.
void reattachUserPage(const UserTables &tables, void *address, physaddr_t frame,
                      MemoryPermissions permissions, MemoryCache cache, bool copied,
                      bool incompressible);

// Replaces a detached entry with one recording the compressed handle.
void compressUserPage(physaddr_t root, void *address, CompressedHandle handle, bool copied);

// The reverse, used when a fault on a compressed entry is resolved.
void decompressUserPage(const UserTables &tables, void *address, physaddr_t physical,
                        MemoryPermissions permissions, MemoryCache cache, bool copied);
} // namespace desktop::kernel

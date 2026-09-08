/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Compressed page store
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <kernel/memory.h>

// Where a page goes when the machine is short of memory and the page cannot be fetched again.
//
// Anonymous memory has nowhere to come from a second time, which is why kernel/memory/memory.md
// says it is never given back. Compressing it in place is not swap: there is no device, no
// writeback and no ordering against a volume, and a page that will not compress is left alone. What
// it buys is a rung on the reclaim ladder between the file cache and ending a process.
//
// This file is the store and nothing else. What to compress and when is reclaim.cpp's.
namespace desktop::kernel {

// Where a compressed page is, in the bits a page table entry has spare.
//
// Thirty-six bits, at 12..47 of an entry on both architectures -- the intersection of the two
// frame number fields, and where a protected entry already puts a frame. A pageset slot has far
// more room than that and uses the same handle, because two encodings of one thing is one more
// than is needed.
//
//     bit 35        an all-zero page, held with no block at all
//     bits 34..6    the store page's frame number
//     bits 5..0     which block of that page
//
// Zero is not a handle. It would name block zero of physical page zero, which the allocator marks
// in use at boot precisely so that zero is never a real address.
using CompressedHandle = uint64_t;

constexpr unsigned kCompressedHandleBits = 36;

// Compresses one page, read through the direct map, and answers where it went.
//
// Zero for a page this would not store, which is not a failure: a page that will not compress
// small enough to be worth storing, and a store that could not take another page because the
// machine has no memory to give it, are both answered the same way and both mean leave the page
// alone. **Compression must never destroy a page it could not store**, so this is the only answer
// that can be given -- which is also why running out of memory is caught here rather than thrown
// at a caller that is part way through taking an address space's entries down.
CompressedHandle compressPage(const void *page);

// Writes the page back where the caller says, which must be a whole page reached through the
// direct map. The handle is still valid afterwards, because installing the page is what has to
// succeed before the block can go.
//
// A block that will not expand is not a corrupt volume, it is this kernel's own compressor
// disagreeing with its own decompressor over memory nothing outside has touched. It panics.
void expandCompressedPage(CompressedHandle handle, void *page);

// Gives the block back. Called after the page it held is somewhere else, or when whatever named it
// is being taken apart.
void releaseCompressedPage(CompressedHandle handle);

// How many pages are held compressed, and how many pages of the machine's memory are holding them.
// The ratio between the two is what says whether this is paying for itself.
// What a handle's block occupies, which is its size class and not the length that went into it.
// Zero for a page held with no block at all.
//
// It exists because the killer ranks by what ending a process would return, and a compressed page
// is not a page of that: counting one as a frame makes a process whose memory compressed ten to one
// look ten times larger than it is, and picks it over processes that really are holding more.
size_t compressedBlockBytes(CompressedHandle handle);

uint64_t compressedPageCount();
uint64_t compressedStorePages();

// How many pages have been expanded back out of the store since boot, which is the counterpart of
// faultReclaimCount and is kept for the same reason: the path that runs leaves nothing else behind.
uint64_t decompressionCount();

// Whether the sweep compresses, and setting it, which answers with what it was.
//
// Only compressing stops. What is already in the store is still expanded when it is touched, for
// the obvious reason: a page nothing could reach would be a page that was lost.
bool compressionEnabled();
bool setCompressionEnabled(bool wanted);

// The four things a sweep does to a page table entry, implemented once per architecture.
//
// They exist rather than reusing mapUserPage because every table above these entries is already
// there -- the entry being replaced is in one -- so there is nothing to build and nothing to report
// building. Reading an entry is not here: a caller that has already found the reservation covering
// an address inspects the entry itself, exactly as the fault path does.
//
// **None of them invalidates anything.** Detaching is the only one that has to, and it is the only
// one a caller does to a run of pages at once, so the invalidation belongs to the caller and is one
// for the run. The other three go from an entry the hardware treats as invalid to another, and an
// invalid translation may not be cached on either architecture.

// The next address at or after `from` and below `limit` whose entry names something, or `limit`.
//
// What a sweep walks an address space with. A table that is not there is skipped whole rather than
// a page at a time, so the cost is one lookup per thing that is mapped and not one per address that
// could have been: a process holding a few megabytes placed a hundred megabytes up is otherwise
// walked from the bottom on every sweep and never reached at all.
uintptr_t nextUserPage(physaddr_t root, uintptr_t from, uintptr_t limit);

// Takes one page down, if the entry still names that frame. Nothing may reach the frame afterwards,
// once the caller has invalidated -- which it must do before reading the page, because a write to a
// page that is present and writable does not fault and would otherwise race whoever is reading it.
bool detachUserPage(physaddr_t root, void *address, physaddr_t frame);

// Puts back a page that was detached and then could not be stored, exactly as it was.
//
// Rebuilt from the mapping rather than from a saved copy of the entry, which is exact for the only
// pages a sweep detaches: a page of anonymous memory and a copy-on-write page that has been copied
// are both mapped at their record's permissions and cache, and the copied bit is carried across.
void reattachUserPage(physaddr_t root, void *address, physaddr_t frame,
                      MemoryPermissions permissions, MemoryCache cache, bool copied);

// Replaces a detached entry with one that says where the page went.
void compressUserPage(physaddr_t root, void *address, CompressedHandle handle, bool copied);

// And the other way, which is what a fault on a compressed entry ends with.
void decompressUserPage(physaddr_t root, void *address, physaddr_t physical,
                        MemoryPermissions permissions, MemoryCache cache, bool copied);
} // namespace desktop::kernel

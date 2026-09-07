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
uint64_t compressedPageCount();
uint64_t compressedStorePages();
} // namespace desktop::kernel

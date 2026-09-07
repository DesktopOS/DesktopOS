/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   LZ4 block compression
 *   Desktop Common Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

// LZ4's block format and nothing around it: no frame, no magic, no checksum. Both callers already
// know how long a compressed block is and already have a checksum of what it sits in, so a
// container would be saying both again.
//
// Chosen because the decompressor is fifty lines and the format is small enough to be sure of.
//
// Compiled into both the kernel and user space, which is why it lives here. The volume writer
// compresses in tools/lz4.py and DesktopFs expands what it wrote; the compressed page store
// compresses and expands within the kernel. One format, and now one implementation of it on this
// side -- the two halves used to be a decompressor in DesktopFs and a compressor in Python, with
// nothing in C++ able to produce a block at all.
//
// A sequence is a token byte, then literals, then a match:
//
//     token       high nibble is the literal count, low nibble is the match length less four
//                 either nibble of fifteen means more bytes follow, each adding itself, a byte of
//                 255 meaning "and more"
//     literals    copied out as they are
//     offset      two bytes, little endian: how far back in what has been written the match starts
//     match       copied byte at a time, because it may overlap what it is being copied into
//
// The last sequence is literals with no match, and the format requires the last five bytes of the
// input to be literals and any match to end at least twelve bytes before the end. Those two rules
// are what let a decompressor copy in wide steps without reading past its input, and are why the
// search stops early.
namespace desktop {

// The largest input compress() will look at, and the reason for it: the greatest offset the format
// can express is 65535, so nothing further back than that is reachable however large the input is.
// Both callers are at or under it -- a DesktopFs chunk is exactly this and a page is a sixteenth of
// it -- so this is a bound that was already true rather than one being imposed.
constexpr size_t kLz4MaximumInput = 65536;

// Where the last four bytes at each position were seen, so that the search is a lookup rather than
// a scan.
//
// The caller's rather than the compressor's, because the compressor allocates nothing: the kernel
// calls it under a spinlock, where allocating is not allowed. Sixteen bits an entry because no
// position in an input this bounded needs more, and an entry is the position plus one so that zero
// means nothing has been seen.
struct Lz4Table {
  uint16_t at[4096];
};

// A compressed block, or zero for an input this could not fit in `capacity`.
//
// A capacity rather than a caller checking the answer afterwards, because the answer would have
// been written past the end of the buffer by then. It is also how a rejection threshold is
// expressed: a caller that will not store more than a given size says so and is told no.
size_t lz4Compress(const uint8_t *from, size_t length, uint8_t *into, size_t capacity,
                   Lz4Table &table);

// The other direction. False for anything that does not expand to exactly `length` bytes, having
// written no more than that many.
//
// Every byte of what DesktopFs passes here comes off a disk, so none of it is trusted: a length
// that runs past either buffer, a match reaching back before the start of the block, and an
// extension byte run that never ends are each refused rather than followed.
bool lz4Expand(const uint8_t *from, size_t fromLength, uint8_t *into, size_t length);
} // namespace desktop

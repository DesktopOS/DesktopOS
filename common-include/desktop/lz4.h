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

// LZ4 block encoding shared by the kernel and user space; tools/lz4.py is the host encoder.
// There is no frame header or checksum. Callers supply input bounds and integrity checks.
//
// A sequence contains a token, literals, a two-byte little-endian match offset and a match.
// The token's high nibble is literal length; its low nibble is match length minus four.
// A nibble of 15 uses extension bytes, with 255 continuing the length. Matches may overlap.
// The final sequence has no match. The encoder keeps the final five bytes literal and
// starts the last match at least twelve bytes before the end, as required by the format.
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

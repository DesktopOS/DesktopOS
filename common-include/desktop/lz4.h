/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// The largest input lz4Compress examines. The format's greatest match offset is 65535, so nothing
// further back is reachable regardless of input size. Both callers fit: a DesktopFs chunk is
// exactly this size and a page is a sixteenth of it.
constexpr size_t kLz4MaximumInput = 65536;

// Where each four-byte sequence was last seen, so the match search is a lookup rather than a scan.
//
// Supplied by the caller because the compressor allocates nothing (the kernel calls it under a
// spinlock). Sixteen-bit entries suffice for inputs this size; each stores position plus one so
// zero means not seen.
struct Lz4Table {
  uint16_t at[4096];
};

// Compresses into `into`, returning the compressed size, or zero if it does not fit in `capacity`.
//
// The capacity is checked during compression, since checking afterwards would be too late to
// prevent overrun. It also expresses a rejection threshold: a caller that will not store more than
// a given size passes that as the capacity.
size_t lz4Compress(const uint8_t *from, size_t length, uint8_t *into, size_t capacity,
                   Lz4Table &table);

// Decompresses. False unless the input expands to exactly `length` bytes; never writes more than
// that.
//
// DesktopFs passes data read from disk, so nothing is trusted: lengths running past either buffer,
// matches reaching before the block start, and unterminated extension byte runs are all rejected.
bool lz4Expand(const uint8_t *from, size_t fromLength, uint8_t *into, size_t length);
} // namespace desktop

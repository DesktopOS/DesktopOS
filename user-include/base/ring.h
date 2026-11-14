/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Byte rings in shared pages
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <stdint.h>
#include <string.h>

// Copies into and out of a ring that two processes share, such as a socket's (<network/socket.h>)
// or a pipe's (<base/pipe.h>).
//
// Indices run freely and wrap at 2^32; a position in the ring is the index modulo its size, which
// is a power of two, so the bytes between two indices are their difference however often either
// has wrapped.
//
// Every process sharing the pages can write all of them, so `size` is never taken from the pages:
// it is the holder's own, and a copy of no more than `size` bytes stays within the ring wherever
// `at` points. Bytes counted from indices in the pages are bounded with ringUsed() first.
namespace desktop::base {

// The bytes between `tail` and `head`, which can say no more than the ring holds whatever the
// pages they came from say.
inline uint32_t ringUsed(uint32_t head, uint32_t tail, uint32_t size) {
  auto used = head - tail;
  return (used < size) ? used : size;
}

// Copies `length` bytes, at most `size`, into the ring at free-running index `at`, wrapping as
// needed.
inline void ringWrite(uint8_t *ring, uint32_t size, uint32_t at, const void *from,
                      uint32_t length) {
  auto offset = at & (size - 1);
  auto first = (length < size - offset) ? length : size - offset;
  memcpy(ring + offset, from, first);
  memcpy(ring, static_cast<const uint8_t *>(from) + first, length - first);
}

// Copies `length` bytes, at most `size`, out of the ring from free-running index `at`, wrapping as
// needed.
inline void ringRead(const uint8_t *ring, uint32_t size, uint32_t at, void *into, uint32_t length) {
  auto offset = at & (size - 1);
  auto first = (length < size - offset) ? length : size - offset;
  memcpy(into, ring + offset, first);
  memcpy(static_cast<uint8_t *>(into) + first, ring, length - first);
}
} // namespace desktop::base

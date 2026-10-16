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
namespace desktop::base {

// Copies `length` bytes into the ring at free-running index `at`, wrapping as needed.
inline void ringWrite(uint8_t *ring, uint32_t size, uint32_t at, const void *from,
                      uint32_t length) {
  auto offset = at & (size - 1);
  auto first = (length < size - offset) ? length : size - offset;
  memcpy(ring + offset, from, first);
  memcpy(ring, static_cast<const uint8_t *>(from) + first, length - first);
}

// Copies `length` bytes out of the ring from free-running index `at`, wrapping as needed.
inline void ringRead(const uint8_t *ring, uint32_t size, uint32_t at, void *into, uint32_t length) {
  auto offset = at & (size - 1);
  auto first = (length < size - offset) ? length : size - offset;
  memcpy(into, ring + offset, first);
  memcpy(static_cast<uint8_t *>(into) + first, ring, length - first);
}
} // namespace desktop::base

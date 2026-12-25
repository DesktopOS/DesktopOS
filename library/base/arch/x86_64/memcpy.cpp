/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   memcpy over llvm-libc's, with large copies by the line
 *   Desktop Base Library
 **********************************************************/
#include "src/string/memory_utils/inline_memcpy.h"
#include <cpuid.h>
#include <immintrin.h>

// Whether a copy of `size` bytes is stored past the cache. Shared with the base library's other
// copy (mapped.cpp).
extern "C" [[gnu::visibility("hidden")]] bool __desktop_copiesPastCache(size_t size);

// llvm-libc's memcpy, with two ways of its own to make a large copy, both a cache line at a time.
// See library/README.md#the-c-library, which has the measurements; apps/memspeed makes them.
namespace {

// From here a copy is made by whole lines, each written from its start. llvm-libc's loop writes the
// later half of each 64 bytes first, and begins in the middle of a line if the destination begins
// at one, so that no two stores in a row are to the same line.
constexpr size_t kLeastLarge = 64 * 1024;
// No copy below this is stored past the cache, whatever the processor says of its caches.
constexpr size_t kLeastStreamed = 256 * 1024;
// The last-level cache taken where the processor describes none.
constexpr size_t kAssumedCache = 4 * 1024 * 1024;

// The size in bytes of the largest cache `leaf` describes, for the processor this runs on, or 0.
// Intel's leaf 4 and AMD's 0x8000001d have one form: a subleaf for each cache, until one of no
// type.
size_t largestCache(unsigned leaf) {
  size_t largest = 0;
  for (unsigned index = 0; index < 16; ++index) {
    unsigned eax, ebx, ecx, edx;
    if (!__get_cpuid_count(leaf, index, &eax, &ebx, &ecx, &edx) || (eax & 0x1f) == 0) {
      break;
    }
    auto line = static_cast<size_t>(ebx & 0xfff) + 1;
    auto partitions = static_cast<size_t>((ebx >> 12) & 0x3ff) + 1;
    auto ways = static_cast<size_t>(ebx >> 22) + 1;
    auto size = ways * partitions * line * (static_cast<size_t>(ecx) + 1);
    largest = size > largest ? size : largest;
  }
  return largest;
}

// The size from which a copy is stored past the cache: half of the last-level cache, where its
// source and destination no longer fit there together. Worked out the first time a copy might be.
// On a computer whose processors have different caches, as the XPS 13's do, it follows the one that
// copy runs on.
size_t streamedFrom() {
  static size_t from = 0;
  auto known = __atomic_load_n(&from, __ATOMIC_RELAXED);
  if (known == 0) {
    auto cache = largestCache(4);
    if (cache == 0) {
      cache = largestCache(0x8000001d);
    }
    known = (cache ? cache : kAssumedCache) / 2;
    known = known > kLeastStreamed ? known : kLeastStreamed;
    __atomic_store_n(&from, known, __ATOMIC_RELAXED);
  }
  return known;
}

// Copies `size` bytes, at least two lines: the first and last 64 as they lie, and the rest a line
// of the destination at a time. Past the cache, with non-temporal stores, a line goes straight to
// memory. A store through the cache first reads a line that is not there, so that a copy too large
// to stay cached moves its destination over the memory bus twice.
template <bool kPastCache>
void copyLines(unsigned char *into, const unsigned char *from, size_t size) {
  constexpr size_t kLine = 64;
  __builtin_memcpy_inline(into, from, kLine);
  __builtin_memcpy_inline(into + size - kLine, from + size - kLine, kLine);
  for (auto at = kLine - (reinterpret_cast<uintptr_t>(into) % kLine); at + kLine <= size;
       at += kLine) {
    auto *line = reinterpret_cast<__m256i *>(into + at);
    const auto *source = reinterpret_cast<const __m256i *>(from + at);
    auto first = _mm256_loadu_si256(source);
    auto second = _mm256_loadu_si256(source + 1);
    if constexpr (kPastCache) {
      _mm256_stream_si256(line, first);
      _mm256_stream_si256(line + 1, second);
    } else {
      _mm256_store_si256(line, first);
      _mm256_store_si256(line + 1, second);
    }
  }
  if constexpr (kPastCache) {
    // Non-temporal stores are not ordered with the stores after them, which may tell another thread
    // that the copy is there.
    _mm_sfence();
  }
}

// memcpy of kLeastLarge bytes or more. memcpy ends in it rather than calling it, so that a small
// copy saves no registers for a large one.
[[gnu::noinline]] void *copyLarge(void *into, const void *from, size_t size) {
  auto *to = static_cast<unsigned char *>(into);
  const auto *source = static_cast<const unsigned char *>(from);
  if (__desktop_copiesPastCache(size)) {
    copyLines<true>(to, source, size);
  } else {
    copyLines<false>(to, source, size);
  }
  return into;
}
} // namespace

bool __desktop_copiesPastCache(size_t size) {
  return (size >= kLeastStreamed) && (size >= streamedFrom());
}

extern "C" [[gnu::visibility("default")]] void *memcpy(void *__restrict into,
                                                       const void *__restrict from, size_t size) {
  if (LIBC_UNLIKELY(size >= kLeastLarge)) {
    [[clang::musttail]] return copyLarge(into, from, size);
  }
  LIBC_NAMESPACE::inline_memcpy(into, from, size);
  return into;
}

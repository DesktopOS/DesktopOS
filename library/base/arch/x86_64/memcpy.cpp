/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   memcpy over llvm-libc's, storing large copies past the cache
 *   Desktop Base Library
 **********************************************************/
#include "src/string/memory_utils/inline_memcpy.h"
#include <cpuid.h>
#include <immintrin.h>

// llvm-libc's memcpy stores through the cache at every size. A store to a line that is not cached
// reads the line first, so a copy too large to stay in the cache moves its destination over the
// memory bus twice, in and back out. One of a quarter of the last-level cache or more is stored
// with non-temporal stores instead, which write each line straight to memory. See
// library/README.md#the-c-library; apps/memspeed compares the two ways by size.
namespace {

// No copy below this streams, whatever the processor says of its caches, and none asks it.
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

// The size from which a copy streams, worked out the first time a copy might. On a computer whose
// processors have different caches, as the XPS 13's do, it follows the one that copy runs on.
size_t streamedFrom() {
  static size_t from = 0;
  auto known = __atomic_load_n(&from, __ATOMIC_RELAXED);
  if (known == 0) {
    auto cache = largestCache(4);
    if (cache == 0) {
      cache = largestCache(0x8000001d);
    }
    known = (cache ? cache : kAssumedCache) / 4;
    known = known > kLeastStreamed ? known : kLeastStreamed;
    __atomic_store_n(&from, known, __ATOMIC_RELAXED);
  }
  return known;
}

// Copies `size` bytes past the cache. Each store but the first 64 bytes' and the last 128's is part
// of a whole line, as a non-temporal one must be to avoid reading the line.
void stream(unsigned char *into, const unsigned char *from, size_t size) {
  constexpr size_t kLine = 64;
  __builtin_memcpy_inline(into, from, kLine);
  __builtin_memcpy_inline(into + size - 2 * kLine, from + size - 2 * kLine, 2 * kLine);
  for (auto at = kLine - (reinterpret_cast<uintptr_t>(into) % kLine); at + 2 * kLine <= size;
       at += 2 * kLine) {
    auto load = [&](size_t offset) {
      return _mm256_loadu_si256(reinterpret_cast<const __m256i *>(from + at + offset));
    };
    auto store = [&](size_t offset, __m256i value) {
      _mm256_stream_si256(reinterpret_cast<__m256i *>(into + at + offset), value);
    };
    auto first = load(0), second = load(32), third = load(64), fourth = load(96);
    store(0, first);
    store(32, second);
    store(64, third);
    store(96, fourth);
  }
  // Non-temporal stores are not ordered with the stores after them, which may tell another thread
  // that the copy is there.
  _mm_sfence();
}

// memcpy of kLeastStreamed bytes or more. memcpy ends in it rather than calling it, so that a small
// copy saves no registers for a large one.
[[gnu::noinline]] void *copyLarge(void *into, const void *from, size_t size) {
  if (size >= streamedFrom()) {
    stream(static_cast<unsigned char *>(into), static_cast<const unsigned char *>(from), size);
  } else {
    LIBC_NAMESPACE::inline_memcpy(into, from, size);
  }
  return into;
}
} // namespace

extern "C" [[gnu::visibility("default")]] void *memcpy(void *__restrict into,
                                                       const void *__restrict from, size_t size) {
  if (LIBC_UNLIKELY(size >= kLeastStreamed)) {
    [[clang::musttail]] return copyLarge(into, from, size);
  }
  LIBC_NAMESPACE::inline_memcpy(into, from, size);
  return into;
}

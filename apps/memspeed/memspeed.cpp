/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   memspeed
 *   Desktop Measurement Utilities
 **********************************************************/
#include <algorithm>
#include <base/process.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(__x86_64__)
#include <cpuid.h>
#include <immintrin.h>
#endif

// Measures how fast the C library's memory functions run on this machine: memcpy, memmove both
// ways through an overlap, memset, memcmp of equal buffers and strlen, each over buffers from a few
// bytes to larger than a processor's caches. Each is called through a volatile pointer, so it is
// the library's function that runs, never a copy the compiler made inline, and repeated until it
// has run for at least `milliseconds` (100 by default, or the last argument). It prints the bytes
// each moved or read a second, in MB of a million bytes, for comparing one build of the C library
// with another on the same machine; see library/README.md, The C library.
//
// `memspeed latency` measures a read whose address the one before gives, over buffers up to 512 MB
// in an order nothing can predict, so the largest count what finding an address costs as well.
//
// `memspeed copies` compares memcpy with other ways of making a large copy, which is how to choose
// the sizes at which it changes from one to another (library/base/arch/x86_64/memcpy.cpp).
namespace {

using Clock = std::chrono::steady_clock;

using Copy = void *(*)(void *, const void *, size_t);
using Set = void *(*)(void *, int, size_t);
using Compare = int (*)(const void *, const void *, size_t);
using Length = size_t (*)(const char *);

Copy volatile copyFunction = memcpy;
Copy volatile moveFunction = memmove;
Set volatile setFunction = memset;
Compare volatile compareFunction = memcmp;
Length volatile lengthFunction = strlen;

// What each call read, so the calls are not taken to be without effect.
volatile size_t sink = 0;

// Bytes a second of `call`, which handles `size` bytes each time, in MB.
template <typename Call> double rate(size_t size, std::chrono::milliseconds least, Call call) {
  uint64_t calls = 0;
  auto start = Clock::now();
  auto elapsed = Clock::duration::zero();
  // Batches, so reading the clock costs little against the smallest sizes.
  auto batch = std::max<size_t>(1, (64 * 1024) / size);
  do {
    for (size_t index = 0; index < batch; ++index) {
      call();
    }
    calls += batch;
    elapsed = Clock::now() - start;
  } while (elapsed < least);
  auto seconds = std::chrono::duration<double>(elapsed).count();
  return static_cast<double>(calls) * static_cast<double>(size) / seconds / 1e6;
}

void functions(std::chrono::milliseconds least) {
  const size_t sizes[] = {8, 64, 256, 4096, 65536, 1 << 20, 16 << 20};
  constexpr size_t kLargest = 16 << 20;

  // Room for a move by 64 bytes either way.
  std::vector<unsigned char> from(kLargest + 64, 0x5a);
  std::vector<unsigned char> into(kLargest + 64, 0xa5);
  std::vector<char> text(kLargest + 1, 'x');

  printf("%10s %10s %10s %10s %10s %10s %10s\n", "bytes", "memcpy", "move up", "move down",
         "memset", "memcmp", "strlen");
  for (auto size : sizes) {
    auto copied = rate(size, least, [&] { copyFunction(into.data(), from.data(), size); });
    auto up = rate(size, least, [&] { moveFunction(into.data() + 64, into.data(), size); });
    auto down = rate(size, least, [&] { moveFunction(into.data(), into.data() + 64, size); });
    auto set = rate(size, least, [&] { setFunction(into.data(), 0x5a, size); });
    // Equal throughout, so all of each is read.
    auto compared =
        rate(size, least, [&] { sink = sink + compareFunction(into.data(), from.data(), size); });
    text[size] = '\0';
    auto measured = rate(size, least, [&] { sink = sink + lengthFunction(text.data()); });
    text[size] = 'x';
    printf("%10zu %10.0f %10.0f %10.0f %10.0f %10.0f %10.0f\n", size, copied, up, down, set,
           compared, measured);
  }
}

// Nanoseconds a read takes that waits for the one before, around every line of a buffer once.
void latencies(std::chrono::milliseconds least) {
  constexpr size_t kLine = 128, kLargest = 512 << 20;
  std::vector<unsigned char> buffer(kLargest + kLine);
  auto *lines = buffer.data() + (kLine - reinterpret_cast<uintptr_t>(buffer.data()) % kLine);

  printf("%10s %10s\n", "KB", "ns");
  for (size_t size = 16 << 10; size <= kLargest; size *= 2) {
    // A full cycle of the lines: the multiplier is one more than a multiple of four, the addend
    // odd.
    auto count = size / kLine;
    for (size_t line = 0; line < count; ++line) {
      auto next = (line * 0x41c64e6d + 12345) % count;
      *reinterpret_cast<void **>(lines + line * kLine) = lines + next * kLine;
    }

    constexpr size_t kBatch = 1 << 16;
    void *at = lines;
    uint64_t reads = 0;
    auto start = Clock::now();
    auto elapsed = Clock::duration::zero();
    do {
      for (size_t i = 0; i < kBatch; ++i) {
        at = *static_cast<void *volatile *>(at);
      }
      reads += kBatch;
      elapsed = Clock::now() - start;
    } while (elapsed < least);
    sink = sink + reinterpret_cast<uintptr_t>(at);
    printf("%10zu %10.1f\n", size >> 10,
           std::chrono::duration<double, std::nano>(elapsed).count() / static_cast<double>(reads));
  }
}

#if defined(__x86_64__)
// Each takes a multiple of 128 bytes, between buffers that start on a line.

// Through the cache.
void *copyCached(void *into, const void *from, size_t size) {
  auto *to = static_cast<__m256i *>(into);
  const auto *source = static_cast<const __m256i *>(from);
  for (size_t at = 0; at < size / 32; at += 2) {
    auto first = _mm256_loadu_si256(source + at);
    auto second = _mm256_loadu_si256(source + at + 1);
    _mm256_store_si256(to + at, first);
    _mm256_store_si256(to + at + 1, second);
  }
  return into;
}

// The vectors of one line, stored past the cache.
void streamLine(__m256i *to, const __m256i *source) {
  auto first = _mm256_loadu_si256(source);
  auto second = _mm256_loadu_si256(source + 1);
  _mm256_stream_si256(to, first);
  _mm256_stream_si256(to + 1, second);
}

void *copyStreamed(void *into, const void *from, size_t size) {
  auto *to = static_cast<__m256i *>(into);
  const auto *source = static_cast<const __m256i *>(from);
  for (size_t at = 0; at < size / 32; at += 4) {
    streamLine(to + at, source + at);
    streamLine(to + at + 2, source + at + 2);
  }
  _mm_sfence();
  return into;
}

// Past the cache, a line of each of four pages in turn, which has more of memory's banks working at
// once and each page's next lines asked for ahead.
void *copyStreamedPages(void *into, const void *from, size_t size) {
  constexpr size_t kPage = 4096 / 32, kAhead = 512 / 32;
  auto *to = static_cast<__m256i *>(into);
  const auto *source = static_cast<const __m256i *>(from);
  for (size_t block = 0; block < size / 32; block += 4 * kPage) {
    for (size_t at = block; at < block + kPage; at += 2) {
      for (size_t page = 0; page < 4 * kPage; page += kPage) {
        _mm_prefetch(reinterpret_cast<const char *>(source + at + page + kAhead), _MM_HINT_T0);
        streamLine(to + at + page, source + at + page);
      }
    }
  }
  _mm_sfence();
  return into;
}

// The processor's own copy, which chooses how to store by size and what is cached.
void *copyString(void *into, const void *from, size_t size) {
  auto *to = into;
  asm volatile("rep movsb" : "+D"(to), "+S"(from), "+c"(size) : : "memory");
  return into;
}

// 'P' or 'E' for the kind of processor this is running on, on a computer with both, or ' '.
char processorKind() {
  unsigned eax, ebx, ecx, edx;
  if (!__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx) || !(edx & (1u << 15)) ||
      !__get_cpuid_count(0x1a, 0, &eax, &ebx, &ecx, &edx)) {
    return ' ';
  }
  return (eax >> 24) == 0x40 ? 'P' : 'E';
}
#else
char processorKind() { return ' '; }
#endif

struct Way {
  const char *name;
  Copy copy;
  // The smallest size it can copy.
  size_t least = 0;
};

const Way kWays[] = {
    {"memcpy", memcpy},
#if defined(__x86_64__)
    {"cached", copyCached},
    {"streamed", copyStreamed},
    {"by 4 pages", copyStreamedPages, 4 * 4096},
    {"rep movsb", copyString},
#endif
};

void readThrough(const unsigned char *bytes, size_t size) {
  uint64_t sum = 0;
  for (size_t at = 0; at < size; at += sizeof(sum)) {
    uint64_t word;
    memcpy(&word, bytes + at, sizeof(word));
    sum += word;
  }
  sink = sink + sum;
}

// Every way of copying at each size, between the same two buffers each time, which are cached where
// they fit, or between new parts of a large pool each time, which are not. `reading` reads each
// copy through after making it, which costs more where the copy went past the cache.
void copies(std::chrono::milliseconds least, bool cached, bool reading) {
  constexpr size_t kKilobyte = 1024, kPool = 128 << 20, kLine = 64;
  const size_t sizes[] = {1,    2,    4,    8,    16,   32,   64,   128,   256,  512,
                          1024, 1536, 2048, 3072, 4096, 6144, 8192, 16384, 65536};
  // Written, so each page is memory of its own.
  std::vector<unsigned char> fromPool(kPool + kLine, 0x5a), intoPool(kPool + kLine, 0xa5);
  auto aligned = [](std::vector<unsigned char> &pool) {
    return pool.data() + (kLine - reinterpret_cast<uintptr_t>(pool.data()) % kLine);
  };
  auto *from = aligned(fromPool), *into = aligned(intoPool);

  printf("\n%s%s:\n%10s", cached ? "The same buffers each time" : "Buffers that are not cached",
         reading ? ", reading each copy" : "", "KB");
  for (const auto &way : kWays) {
    printf(" %10s", way.name);
  }
  printf("\n");
  for (auto kilobytes : sizes) {
    auto size = kilobytes * kKilobyte;
    printf("%10zu", kilobytes);
    for (const auto &way : kWays) {
      if (size < way.least) {
        printf(" %9s ", "-");
        continue;
      }
      Copy volatile copy = way.copy;
      size_t at = 0;
      auto before = processorKind();
      auto copied = rate(size, least, [&] {
        copy(into + at, from + at, size);
        if (reading) {
          readThrough(into + at, size);
        }
        if (!cached) {
          at = at + 2 * size <= kPool ? at + size : 0;
        }
      });
      auto after = processorKind();
      printf(" %9.0f%c", copied, before == after ? after : '*');
    }
    printf("\n");
  }
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto comparing = argc > 1 && strcmp(argv[1], "copies") == 0;
  auto chasing = argc > 1 && strcmp(argv[1], "latency") == 0;
  auto given = (comparing || chasing) ? 2 : 1;
  auto least = std::chrono::milliseconds(argc > given ? std::max(1, atoi(argv[given])) : 100);
  if (chasing) {
    latencies(least);
    return 0;
  }
  if (comparing) {
    for (auto reading : {false, true}) {
      copies(least, true, reading);
      copies(least, false, reading);
    }
    if (processorKind() != ' ') {
      printf("\nP or E is the kind of processor each ran on, and * a change between them.\n");
    }
    printf("\n");
  } else {
    functions(least);
  }
  printf("MB a second, of a million bytes, each call repeated for at least %lld ms.\n",
         static_cast<long long>(least.count()));
  return 0;
}

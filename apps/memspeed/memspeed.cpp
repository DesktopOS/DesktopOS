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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

// Measures how fast the C library's memory functions run on this machine: memcpy, memmove both
// ways through an overlap, memset, memcmp of equal buffers and strlen, each over buffers from a few
// bytes to larger than a processor's caches. Each is called through a volatile pointer, so it is
// the library's function that runs, never a copy the compiler made inline, and repeated until it
// has run for at least `milliseconds` (100 by default, or the first argument). It prints the bytes
// each moved or read a second, in MB of a million bytes, for comparing one build of the C library
// with another on the same machine; see library/README.md, The C library.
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
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto least = std::chrono::milliseconds(argc > 1 ? std::max(1, atoi(argv[1])) : 100);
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
  printf("MB a second, of a million bytes, each call repeated for at least %lld ms.\n",
         static_cast<long long>(least.count()));
  return 0;
}

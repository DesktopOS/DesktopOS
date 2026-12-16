/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The C library's memory and string functions
 *   Desktop Test Suite
 **********************************************************/
#include <algorithm>
#include <base/log.h>
#include <cstdint>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

// memcpy, memmove, memset, memcmp, memchr and strlen, which the C library takes from llvm-libc
// (library/README.md#the-c-library), each checked against a byte at a time over every length to a
// few hundred bytes from every alignment a vector has: the lengths where their heads, tails and
// loops change over, and memcpy over a few large ones too. Each is called through a volatile
// pointer, so it is the library's that runs rather than a copy the compiler made inline.
namespace desktop {
namespace {

void *(*volatile copyFunction)(void *, const void *, size_t) = memcpy;
void *(*volatile moveFunction)(void *, const void *, size_t) = memmove;
void *(*volatile setFunction)(void *, int, size_t) = memset;
int (*volatile compareFunction)(const void *, const void *, size_t) = memcmp;
void *(*volatile findFunction)(const void *, int, size_t) = memchr;
size_t (*volatile lengthFunction)(const char *) = strlen;

constexpr size_t kLongest = 300;
constexpr size_t kAlignments = 64;

// A pattern no shift of itself matches, so a byte copied from the wrong place shows.
unsigned char patterned(size_t index) { return static_cast<unsigned char>((index * 7 + 3) % 251); }

int sign(int value) { return (value > 0) - (value < 0); }

int checkCopies() {
  int failures = 0;
  std::vector<unsigned char> source(kLongest + kAlignments * 2), into(source.size()),
      expected(source.size());
  for (size_t index = 0; index < source.size(); ++index) {
    source[index] = patterned(index);
  }
  for (size_t length = 0; length <= kLongest && !failures; ++length) {
    for (size_t from = 0; from < kAlignments && !failures; from += 3) {
      for (size_t to = 0; to < kAlignments && !failures; to += 5) {
        std::fill(into.begin(), into.end(), 0xee);
        expected = into;
        for (size_t index = 0; index < length; ++index) {
          expected[to + index] = source[from + index];
        }
        auto *result = copyFunction(into.data() + to, source.data() + from, length);
        if (result != into.data() + to || into != expected) {
          base::logError("memcpy of %zu bytes from offset %zu to %zu is wrong.", length, from, to);
          ++failures;
        }
      }
    }
  }
  return failures;
}

// Copies large enough that the library may make them a line at a time, or past the cache, with the
// bytes either side of each left alone. The sizes are either side of where it changes over: 64 KB,
// and half of most processors' last-level cache.
int checkLargeCopies() {
  constexpr size_t kMegabyte = 1024 * 1024;
  const size_t lengths[] = {64 * 1024 - 1,     64 * 1024,         64 * 1024 + 63,
                            256 * 1024,        kMegabyte + 13,    2 * kMegabyte + 1,
                            4 * kMegabyte - 3, 9 * kMegabyte + 64};
  std::vector<unsigned char> source(9 * kMegabyte + kAlignments * 2), into(source.size());
  for (size_t index = 0; index < source.size(); ++index) {
    source[index] = patterned(index);
  }
  for (auto length : lengths) {
    for (size_t from : {0, 1, 32}) {
      for (size_t to : {1, 17, 63, 64}) {
        std::fill(into.begin(), into.end(), 0xee);
        auto *result = copyFunction(into.data() + to, source.data() + from, length);
        auto begin = into.begin() + static_cast<ptrdiff_t>(to);
        auto end = begin + static_cast<ptrdiff_t>(length);
        auto untouched = [](unsigned char byte) { return byte == 0xee; };
        if (result != into.data() + to ||
            !std::equal(begin, end, source.begin() + static_cast<ptrdiff_t>(from)) ||
            !std::all_of(into.begin(), begin, untouched) ||
            !std::all_of(end, into.end(), untouched)) {
          base::logError("memcpy of %zu bytes from offset %zu to %zu is wrong.", length, from, to);
          return 1;
        }
      }
    }
  }
  return 0;
}

// Within one buffer, the destination before the source and after it, by every distance to a vector
// and some beyond, as memmove must copy as though through a buffer of its own.
int checkMoves() {
  int failures = 0;
  // Room for the farthest move back from the first source, and forward from the last.
  constexpr size_t kFirst = 80;
  std::vector<unsigned char> buffer(kFirst + kAlignments + 70 + kLongest), expected;
  for (size_t length = 0; length <= kLongest && !failures; length += (length < 64 ? 1 : 7)) {
    for (size_t from = kFirst; from < kFirst + kAlignments && !failures; from += 7) {
      for (ptrdiff_t distance = -70; distance <= 70 && !failures; distance += 3) {
        for (size_t index = 0; index < buffer.size(); ++index) {
          buffer[index] = patterned(index);
        }
        expected = buffer;
        auto to = static_cast<size_t>(static_cast<ptrdiff_t>(from) + distance);
        std::vector<unsigned char> moved(buffer.begin() + static_cast<ptrdiff_t>(from),
                                         buffer.begin() + static_cast<ptrdiff_t>(from + length));
        std::copy(moved.begin(), moved.end(), expected.begin() + static_cast<ptrdiff_t>(to));
        auto *result = moveFunction(buffer.data() + to, buffer.data() + from, length);
        if (result != buffer.data() + to || buffer != expected) {
          base::logError("memmove of %zu bytes by %td is wrong.", length, distance);
          ++failures;
        }
      }
    }
  }
  return failures;
}

int checkSets() {
  int failures = 0;
  std::vector<unsigned char> buffer(kLongest + kAlignments * 2), expected;
  for (size_t length = 0; length <= kLongest && !failures; ++length) {
    for (size_t at = 0; at < kAlignments && !failures; at += 3) {
      std::fill(buffer.begin(), buffer.end(), 0xee);
      expected = buffer;
      std::fill(expected.begin() + static_cast<ptrdiff_t>(at),
                expected.begin() + static_cast<ptrdiff_t>(at + length), 0x5a);
      // The value is taken as an unsigned char, whatever bits above it the int has.
      auto *result = setFunction(buffer.data() + at, 0x15a, length);
      if (result != buffer.data() + at || buffer != expected) {
        base::logError("memset of %zu bytes at offset %zu is wrong.", length, at);
        ++failures;
      }
    }
  }
  return failures;
}

// Equal buffers, and ones differing at each place in turn, either way: memcmp's sign is the first
// differing byte's, compared as unsigned.
int checkCompares() {
  int failures = 0;
  std::vector<unsigned char> first(kLongest + kAlignments), second(first.size());
  for (size_t length = 0; length <= 200 && !failures; ++length) {
    for (size_t at = 0; at < kAlignments && !failures; at += 7) {
      for (size_t index = 0; index < first.size(); ++index) {
        first[index] = second[index] = patterned(index);
      }
      if (compareFunction(first.data() + at, second.data() + at, length) != 0) {
        base::logError("memcmp of %zu equal bytes at offset %zu is not 0.", length, at);
        ++failures;
      }
      for (size_t differs = 0; differs < length && !failures; ++differs) {
        auto saved = second[at + differs];
        second[at + differs] = static_cast<unsigned char>(first[at + differs] ^ 0x80);
        auto expected = first[at + differs] < second[at + differs] ? -1 : 1;
        if (sign(compareFunction(first.data() + at, second.data() + at, length)) != expected ||
            sign(compareFunction(second.data() + at, first.data() + at, length)) != -expected) {
          base::logError("memcmp of %zu bytes differing at %zu is wrong.", length, differs);
          ++failures;
        }
        second[at + differs] = saved;
      }
    }
  }
  return failures;
}

// The byte sought at each place, just past the bytes asked about, and nowhere.
int checkFinds() {
  int failures = 0;
  std::vector<unsigned char> buffer(kLongest + kAlignments * 2, 0x11);
  for (size_t length = 0; length <= 200 && !failures; ++length) {
    for (size_t at = 0; at < kAlignments && !failures; at += 3) {
      auto *start = buffer.data() + at;
      if (findFunction(start, 0x22, length)) {
        base::logError("memchr found what is not in %zu bytes at offset %zu.", length, at);
        ++failures;
      }
      start[length] = 0x22;
      if (findFunction(start, 0x22, length)) {
        base::logError("memchr found the byte just past %zu bytes at offset %zu.", length, at);
        ++failures;
      }
      start[length] = 0x11;
      for (size_t place = 0; place < length && !failures; ++place) {
        start[place] = 0x22;
        if (findFunction(start, 0x122, length) != start + place) {
          base::logError("memchr missed the byte %zu into %zu at offset %zu.", place, length, at);
          ++failures;
        }
        start[place] = 0x11;
      }
    }
  }
  return failures;
}

// Every length from every alignment, and strings ending at a page's last byte with the next page
// not mapped, which a search a vector at a time must not read into.
int checkLengths() {
  int failures = 0;
  std::vector<char> text(kLongest + kAlignments + 1, 'x');
  for (size_t length = 0; length <= kLongest && !failures; ++length) {
    for (size_t at = 0; at < kAlignments && !failures; ++at) {
      text[at + length] = '\0';
      if (lengthFunction(text.data() + at) != length) {
        base::logError("strlen of %zu bytes at offset %zu is wrong.", length, at);
        ++failures;
      }
      text[at + length] = 'x';
    }
  }

  auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  auto *mapped = static_cast<char *>(
      mmap(nullptr, page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  if (mapped == MAP_FAILED || munmap(mapped + page, page)) {
    base::logError("No page ending at an unmapped one for strlen and memchr.");
    return failures + 1;
  }
  memset(mapped, 'x', page);
  mapped[page - 1] = '\0';
  for (size_t length = 0; length < 100 && !failures; ++length) {
    auto *start = mapped + page - 1 - length;
    if (lengthFunction(start) != length ||
        findFunction(start, '\0', length + 1) != mapped + page - 1) {
      base::logError("strlen or memchr of %zu bytes ending a page is wrong.", length);
      ++failures;
    }
  }
  munmap(mapped, page);
  return failures;
}
} // namespace

int testMemoryFunctions() {
  return checkCopies() + checkLargeCopies() + checkMoves() + checkSets() + checkCompares() +
         checkFinds() + checkLengths();
}
} // namespace desktop

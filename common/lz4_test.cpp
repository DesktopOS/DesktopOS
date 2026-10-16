/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   LZ4 block compression tests
 *   Desktop Common Component
 **********************************************************/
#include <desktop/lz4.h>

#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

// A block format is arithmetic over memory, so it is checkable on the build machine without
// booting anything -- the arrangement services/vfs/naming_test.cpp uses.
//
// What tools/lz4_test.py checks is that the Python compressor and the Python decompressor agree.
// What this checks is that the C++ pair agree, and that the C++ decompressor refuses input it
// should. The two implementations are deliberately not compared byte for byte: tools/lz4.py keys
// its search on the bytes and never collides, while this one keys on a hash and so finds slightly
// different matches. They produce the same format and expand to the same input, which is the whole
// of what has to be true. What holds them to it is the running system reading a compressed install
// volume byte for byte.
namespace {

int failures = 0;
desktop::Lz4Table table;

void fail(const std::string &what) {
  printf("%s\n", what.c_str());
  ++failures;
}

// Compresses and expands, checking the result is the input again. The buffer is generous, since
// what a short or incompressible input costs is checked separately below.
void roundTrip(const std::string &what, const std::vector<uint8_t> &data) {
  std::vector<uint8_t> block(data.size() + data.size() / 2 + 64);
  auto length = desktop::lz4Compress(data.data(), data.size(), block.data(), block.size(), table);
  if (!length && !data.empty()) {
    fail(what + ": would not compress at all");
    return;
  }

  std::vector<uint8_t> back(data.size());
  if (!desktop::lz4Expand(block.data(), length, back.data(), data.size())) {
    fail(what + ": refused its own block of " + std::to_string(length) + " byte(s)");
    return;
  }

  if (back != data) {
    fail(what + ": expanded to something else");
  }
}

std::vector<uint8_t> counting(size_t length) {
  std::vector<uint8_t> data(length);
  for (size_t at = 0; at < length; ++at) {
    data[at] = static_cast<uint8_t>(at);
  }

  return data;
}

// Not random, but not compressible either: every four bytes differ from every other four, which is
// what stops the search finding anything.
std::vector<uint8_t> noise(size_t length) {
  std::vector<uint8_t> data(length);
  uint32_t state = 12345;
  for (size_t at = 0; at < length; ++at) {
    state = state * 1103515245u + 12345u;
    data[at] = static_cast<uint8_t>(state >> 24);
  }

  return data;
}

// One block, then that many bytes of filler, then the same block again -- so the only match there
// is sits exactly `gap` bytes back.
std::vector<uint8_t> repeatAcross(size_t gap) {
  std::vector<uint8_t> data;
  auto marker = counting(64);
  data.insert(data.end(), marker.begin(), marker.end());
  auto filler = noise(gap - 64);
  data.insert(data.end(), filler.begin(), filler.end());
  data.insert(data.end(), marker.begin(), marker.end());

  // The format keeps its last twelve bytes clear of any match, so a copy at the very end would not
  // be looked for whatever the offset was.
  auto tail = noise(32);
  data.insert(data.end(), tail.begin(), tail.end());
  return data;
}

void checkRefused(const std::string &what, const std::vector<uint8_t> &block, size_t length) {
  std::vector<uint8_t> back(length);
  if (desktop::lz4Expand(block.data(), block.size(), back.data(), length)) {
    fail(what + ": accepted");
  }
}
} // namespace

int main() {
  // The lengths tools/lz4_test.py names: either side of the four byte minimum match, either side
  // of the twelve bytes no match may reach into, and either side of the fifteen a nibble holds.
  for (size_t length : {0u, 1u, 3u, 4u, 5u, 11u, 12u, 13u, 16u, 17u, 255u, 256u, 4096u}) {
    roundTrip("counting to " + std::to_string(length), counting(length));
    roundTrip("noise of " + std::to_string(length), noise(length));
  }

  // A run of one byte, which is a match that overlaps its own destination -- the case the
  // decompressor cannot answer with a memcpy.
  roundTrip("ten thousand of one byte", std::vector<uint8_t>(10000, 0x5a));

  // A page of zeroes, which is what the compressed page store meets most often.
  roundTrip("a page of zeroes", std::vector<uint8_t>(4096, 0));

  // A match at the furthest offset there is. The input bound is what settles that number: an
  // input of kLz4MaximumInput whose last twelve bytes may hold no match leaves 65440 as the
  // greatest gap expressible, which is under the 65535 an offset field holds. So the format's own
  // limit cannot be reached from here, and the check against it in the compressor is there to keep
  // the bound and the field from ever disagreeing rather than because anything meets it.
  for (size_t gap : {1024u, 32768u, 65440u}) {
    roundTrip("a match " + std::to_string(gap) + " bytes back", repeatAcross(gap));
  }

  // The bound on the input, which exists because nothing beyond it is reachable anyway.
  {
    std::vector<uint8_t> data(desktop::kLz4MaximumInput + 1, 0);
    std::vector<uint8_t> block(data.size());
    if (desktop::lz4Compress(data.data(), data.size(), block.data(), block.size(), table)) {
      fail("an input past the maximum: compressed");
    }
  }

  // A short capacity is refused rather than overrun. The canary either side is what says so: a
  // compressor that wrote past its buffer would have moved one of them.
  {
    auto data = noise(4096);
    std::vector<uint8_t> buffer(600, 0xcc);
    auto length = desktop::lz4Compress(data.data(), data.size(), buffer.data() + 50, 500, table);
    if (length) {
      fail("noise into 500 bytes: compressed to " + std::to_string(length));
    }

    for (size_t at = 0; at < buffer.size(); ++at) {
      if (((at < 50) || (at >= 550)) && (buffer[at] != 0xcc)) {
        fail("a short capacity: wrote outside its buffer at " + std::to_string(at));
        break;
      }
    }
  }

  // What tools/lz4_test.py cannot check at all, because nothing in Python is handed a block it did
  // not make: every byte DesktopFs expands comes off a disk.
  checkRefused("a match reaching back past the start", {0x01, 0x41, 0x10, 0x00}, 16);
  checkRefused("an offset of zero", {0x01, 0x41, 0x00, 0x00}, 16);
  checkRefused("an extension byte run that never ends", {0xf0, 0xff, 0xff}, 16);
  checkRefused("a literal count past the end of the block", {0x50, 0x41}, 16);
  checkRefused("a token with no room for an offset", {0x11, 0x41, 0x01}, 16);
  checkRefused("a block that expands to too little", {0x10, 0x41}, 16);
  checkRefused("a block that expands to too much", {0x40, 0x41, 0x42, 0x43, 0x44}, 2);

  if (failures) {
    printf("%d LZ4 check(s) failed\n", failures);
    return 1;
  }

  printf("Every LZ4 check passed.\n");
  return 0;
}

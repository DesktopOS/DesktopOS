/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   CDC NCM transfer block tests
 **********************************************************/
#include "ntb.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
using namespace desktop::usb_ethernet;

// A GET_NTB_PARAMETERS answer: both formats, 16 KiB blocks in and out, and datagrams and tables
// aligned to four bytes.
const uint8_t kParameters[] = {0x1c, 0x00, 0x03, 0x00, 0x00, 0x40, 0x00, 0x00, 0x04, 0x00,
                               0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00,
                               0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00};

void put16(std::vector<uint8_t> &block, size_t at, uint16_t value) {
  block[at] = static_cast<uint8_t>(value);
  block[at + 1] = static_cast<uint8_t>(value >> 8);
}

// A received block as a device builds one: header, a table at `table` listing `frames`, frames
// after it.
std::vector<uint8_t> block(size_t size, size_t table,
                           const std::vector<std::pair<uint16_t, uint16_t>> &frames) {
  std::vector<uint8_t> bytes(size);
  memcpy(bytes.data(), "NCMH", 4);
  put16(bytes, 4, 12);
  put16(bytes, 6, 7);
  put16(bytes, 8, static_cast<uint16_t>(size));
  put16(bytes, 10, static_cast<uint16_t>(table));
  memcpy(bytes.data() + table, "NCM0", 4);
  put16(bytes, table + 4, static_cast<uint16_t>(8 + 4 * (frames.size() + 1)));
  put16(bytes, table + 6, 0);
  for (size_t i = 0; i < frames.size(); ++i) {
    put16(bytes, table + 8 + i * 4, frames[i].first);
    put16(bytes, table + 10 + i * 4, frames[i].second);
  }
  return bytes;
}

void testParameters() {
  NtbParameters parameters;
  assert(parseNtbParameters(kParameters, sizeof(kParameters), parameters));
  assert(parameters.supportsNtb32());
  assert(parameters.inMaxSize == 16384 && parameters.outMaxSize == 16384);
  assert(parameters.outDivisor == 4 && parameters.outRemainder == 0);
  assert(parameters.outAlignment == 4 && parameters.outMaxDatagrams == 0);
  assert(!parseNtbParameters(kParameters, 27, parameters));

  // A divisor that is no power of two, and a remainder beyond it, as Linux corrects them.
  uint8_t odd[sizeof(kParameters)];
  memcpy(odd, kParameters, sizeof(odd));
  odd[20] = 6;
  odd[22] = 9;
  odd[24] = 2;
  assert(parseNtbParameters(odd, sizeof(odd), parameters));
  assert(parameters.outDivisor == 4 && parameters.outRemainder == 0 &&
         parameters.outAlignment == 4);

  // Only 32-bit blocks: refused.
  odd[2] = 2;
  assert(!parseNtbParameters(odd, sizeof(odd), parameters));
}

void testReceive() {
  std::vector<Datagram> datagrams;
  auto bytes = block(400, 12, {{40, 60}, {100, 98}, {200, 150}});
  assert(parseNtb16(bytes.data(), bytes.size(), datagrams));
  assert(datagrams.size() == 3);
  assert(datagrams[0].offset == 40 && datagrams[0].length == 60);
  assert(datagrams[2].offset == 200 && datagrams[2].length == 150);

  // Out of the block, or shorter than an Ethernet header: skipped, the rest kept.
  bytes = block(300, 12, {{40, 60}, {250, 98}, {120, 10}, {150, 20}});
  assert(parseNtb16(bytes.data(), bytes.size(), datagrams));
  assert(datagrams.size() == 2 && datagrams[1].offset == 150);

  // A zero entry ends the list early.
  bytes = block(300, 12, {{40, 60}, {0, 0}, {150, 20}});
  assert(parseNtb16(bytes.data(), bytes.size(), datagrams));
  assert(datagrams.size() == 1);

  // Two tables, the second at the end, as some devices place it.
  bytes = block(512, 12, {{40, 60}});
  memcpy(bytes.data() + 480, "NCM0", 4);
  put16(bytes, 480 + 4, 16);
  put16(bytes, 480 + 8, 100);
  put16(bytes, 480 + 10, 70);
  put16(bytes, 12 + 6, 480);
  assert(parseNtb16(bytes.data(), bytes.size(), datagrams));
  assert(datagrams.size() == 2 && datagrams[1].length == 70);

  // A table naming itself as the next loops; the walk gives up.
  put16(bytes, 480 + 6, 480);
  assert(!parseNtb16(bytes.data(), bytes.size(), datagrams));

  // Wrong signatures, a table past the end, a short table.
  bytes = block(200, 12, {{40, 60}});
  bytes[3] = 'X';
  assert(!parseNtb16(bytes.data(), bytes.size(), datagrams));
  bytes = block(200, 12, {{40, 60}});
  bytes[15] = '1';
  assert(!parseNtb16(bytes.data(), bytes.size(), datagrams));
  bytes = block(200, 12, {{40, 60}});
  put16(bytes, 10, 196);
  assert(!parseNtb16(bytes.data(), bytes.size(), datagrams));
  bytes = block(200, 12, {{40, 60}});
  put16(bytes, 16, 12);
  assert(!parseNtb16(bytes.data(), bytes.size(), datagrams));
  assert(!parseNtb16(bytes.data(), 11, datagrams));
}

void testSend() {
  NtbParameters parameters;
  assert(parseNtbParameters(kParameters, sizeof(kParameters), parameters));

  // Remainder 0 on a divisor of 4 puts each payload on four bytes, so each datagram at 2 modulo 4.
  Ntb16Writer writer(parameters, 2048, 4);
  assert(writer.fits(60));
  auto first = writer.add(60);
  auto second = writer.add(1000);
  assert(first % 4 == 2 && second % 4 == 2 && second >= first + 60);
  assert(!writer.fits(1000));
  assert(writer.fits(900));

  std::vector<uint8_t> bytes(2048, 0xaa);
  memset(bytes.data() + first, 1, 60);
  memset(bytes.data() + second, 2, 1000);
  auto length = writer.finish(bytes.data(), 5, 512);
  assert(length == second + 1000);

  // What was written reads back as the same datagrams, with zeroed padding.
  std::vector<Datagram> datagrams;
  assert(parseNtb16(bytes.data(), length, datagrams));
  assert(datagrams.size() == 2);
  assert(datagrams[0].offset == first && datagrams[0].length == 60);
  assert(datagrams[1].offset == second && datagrams[1].length == 1000);
  assert(bytes[6] == 5 && bytes[7] == 0);
  assert(bytes[first - 2] == 0 && bytes[first - 1] == 0 && bytes[first] == 1);
  assert(bytes[second - 1] == 1 && bytes[second] == 2);

  // At most four datagrams, as asked.
  writer.reset();
  for (int i = 0; i < 4; ++i) {
    assert(writer.fits(60));
    writer.add(60);
  }
  assert(!writer.fits(60));

  // A block that is a whole number of packets ends with a short one: one more byte.
  writer.reset();
  auto offset = writer.add(60);
  auto exact = offset + 60;
  auto padded = writer.finish(bytes.data(), 6, static_cast<uint16_t>(exact));
  assert(padded == exact + 1 && bytes[exact] == 0);
  assert(bytes[8] == static_cast<uint8_t>(padded));
}
} // namespace

int main() {
  testParameters();
  testReceive();
  testSend();
  printf("NCM transfer block tests passed.\n");
  return 0;
}

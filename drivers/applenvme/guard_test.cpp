/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Test of what may be written of a Mac's SSD
 *   Desktop Drivers
 **********************************************************/
// Which blocks the driver of a Mac's SSD lets be written, on the build machine.
#include "../../services/volumes/guidtable.h"
#include "guard.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <desktop/partition_types.h>
#include <string>
#include <vector>

namespace desktop::nvme {
namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

constexpr uint32_t kBlock = 4096;
constexpr uint64_t kDiskBlocks = 122138133;
constexpr uint64_t kFirstUsable = 6;
constexpr uint64_t kLastUsable = kDiskBlocks - 6;

constexpr const char *kApfs = "7c3457ef-0000-11aa-aa11-00306543ecac";
constexpr const char *kAppleBoot = "69646961-6700-11aa-aa11-00306543ecac";
constexpr const char *kAppleRecovery = "52637672-7900-11aa-aa11-00306543ecac";

struct Partition {
  const char *type;
  uint64_t first;
  uint64_t last;
};

// A GUID as a table stores it, whose first three numbers are little-endian.
void putGuid(uint8_t *to, const std::string &text) {
  static constexpr int kPlaces[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
  size_t at = 0;
  for (int place : kPlaces) {
    if (text[at] == '-') {
      ++at;
    }
    to[place] = static_cast<uint8_t>(std::stoi(text.substr(at, 2), nullptr, 16));
    at += 2;
  }
}

void seal(std::vector<uint8_t> &table) {
  auto *header = table.data();
  volumes::writeLittle(header + volumes::kGptEntryChecksumOffset,
                       volumes::checksum(header + kBlock, 128 * 128));
  volumes::writeLittle(header + volumes::kGptHeaderChecksumOffset, 0);
  volumes::writeLittle(header + volumes::kGptHeaderChecksumOffset,
                       volumes::checksum(header, volumes::kGptHeaderSize));
}

std::vector<uint8_t> build(const std::vector<Partition> &partitions) {
  std::vector<uint8_t> table(size_t{WriteGuard::tableBlocks(kBlock)} * kBlock);
  auto *header = table.data();
  std::memcpy(header, volumes::kGptSignature, volumes::kGptSignatureSize);
  volumes::writeLittle(header + volumes::kGptRevisionOffset, volumes::kGptRevision);
  volumes::writeLittle(header + volumes::kGptHeaderSizeOffset, volumes::kGptHeaderSize);
  volumes::writeLittle64(header + volumes::kGptMyBlockOffset, 1);
  volumes::writeLittle64(header + volumes::kGptAlternateBlockOffset, kDiskBlocks - 1);
  volumes::writeLittle64(header + volumes::kGptFirstUsableOffset, kFirstUsable);
  volumes::writeLittle64(header + volumes::kGptLastUsableOffset, kLastUsable);
  volumes::writeLittle64(header + volumes::kGptEntryBlockOffset, 2);
  volumes::writeLittle(header + volumes::kGptEntryCountOffset, 128);
  volumes::writeLittle(header + volumes::kGptEntrySizeOffset, 128);
  auto *entry = header + kBlock;
  for (const auto &partition : partitions) {
    putGuid(entry, partition.type);
    volumes::writeLittle64(entry + volumes::kGptFirstBlockOffset, partition.first);
    volumes::writeLittle64(entry + volumes::kGptLastBlockOffset, partition.last);
    entry += 128;
  }
  seal(table);
  return table;
}

const std::vector<Partition> kMacAlone{{kAppleBoot, 6, 127999},
                                       {kApfs, 128000, 113999999},
                                       {kEfiPartitionType, 114000000, 114099999},
                                       {kAppleRecovery, 120000000, 121300000}};

std::vector<Partition> with(std::vector<Partition> more) {
  auto all = kMacAlone;
  all.insert(all.end(), more.begin(), more.end());
  return all;
}

// The laptop as the plan has it: two systems and a user volume between the EFI system partition and
// Apple's recovery.
const std::vector<Partition> kInstalled = with({{kSystemPartitionType, 114100000, 114349999},
                                                {kSystemPartitionType, 114350000, 114599999},
                                                {kVolumePartitionType, 114600000, 119999999}});

bool reads(WriteGuard &guard, const std::vector<uint8_t> &table) {
  return guard.read(table.data(), kBlock, kDiskBlocks);
}

void macAlone() {
  WriteGuard guard;
  check("nothing is written before a table is read", !guard.any() && !guard.allows(114100000, 1));
  check("a Mac's own table reads", reads(guard, build(kMacAlone)));
  check("and nothing of it is written, its EFI system partition included",
        !guard.any() && !guard.allows(114000000, 1) && !guard.allows(0, 1) && !guard.allows(1, 1));
}

void installed() {
  WriteGuard guard;
  check("a table with ours reads", reads(guard, build(kInstalled)) && guard.any());
  check("the first and last blocks of ours are written",
        guard.allows(114100000, 1) && guard.allows(114349999, 1) && guard.allows(114350000, 1) &&
            guard.allows(119999999, 1));
  check("and all of one", guard.allows(114100000, 250000));
  check("and the EFI system partition", guard.allows(114000000, 100000));
  check("but not across two of ours", !guard.allows(114349999, 2));
  check("nor into or out of Apple's", !guard.allows(119999999, 2) && !guard.allows(113999999, 2) &&
                                          !guard.allows(120000000, 1) && !guard.allows(128000, 1) &&
                                          !guard.allows(6, 1));
  check("nor the table or its copy", !guard.allows(0, 1) && !guard.allows(1, 1) &&
                                         !guard.allows(5, 1) && !guard.allows(kDiskBlocks - 1, 1) &&
                                         !guard.allows(kDiskBlocks - 5, 1));
  check("nor no blocks, nor more than there are", !guard.allows(114100000, 0) &&
                                                      !guard.allows(114100000, UINT64_MAX) &&
                                                      !guard.allows(UINT64_MAX, 2));
}

void volumeAlone() {
  WriteGuard guard;
  check("a volume alone is written, and not the EFI system partition",
        reads(guard, build(with({{kVolumePartitionType, 114100000, 114349999}}))) &&
            guard.allows(114100000, 1) && !guard.allows(114000000, 1));
}

void damaged() {
  auto refused = [](const char *what, const std::vector<uint8_t> &table) {
    WriteGuard guard;
    check("a good table reads", reads(guard, build(kInstalled)));
    check(what, !reads(guard, table) && !guard.any() && !guard.allows(114100000, 1));
  };
  auto table = build(kInstalled);
  table[kBlock + 33] ^= 1;
  refused("an entry that does not match its checksum", table);

  table = build(kInstalled);
  table[volumes::kGptLastUsableOffset] ^= 1;
  refused("a header that does not", table);

  table = build(kInstalled);
  volumes::writeLittle64(table.data() + volumes::kGptLastUsableOffset, kDiskBlocks);
  seal(table);
  refused("a table for a larger disk", table);

  table = build(kInstalled);
  volumes::writeLittle64(table.data() + volumes::kGptFirstUsableOffset, 1);
  seal(table);
  refused("one whose partitions may be where it is itself", table);

  refused("no table", std::vector<uint8_t>(table.size()));
  refused("one of ours over one of Apple's",
          build(with({{kSystemPartitionType, 119999999, 120000000}})));
  refused("one of ours inside one of Apple's",
          build(with({{kSystemPartitionType, 200000, 200001}})));
  refused("one that ends before it starts",
          build(with({{kSystemPartitionType, 114349999, 114100000}})));
  refused("one past the end", build(with({{kSystemPartitionType, 121400000, kDiskBlocks}})));
}
} // namespace
} // namespace desktop::nvme

int main() {
  using namespace desktop::nvme;
  macAlone();
  installed();
  volumeAlone();
  damaged();
  if (!failures) {
    std::printf("All checks passed.\n");
  }
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GUID partition tables
 *   Desktop Core Program
 **********************************************************/
#include "guidtable.h"

#include <algorithm>
#include <cstring>

namespace desktop::volumes {

uint32_t readLittle(const uint8_t *from) {
  return static_cast<uint32_t>(from[0]) | (static_cast<uint32_t>(from[1]) << 8) |
         (static_cast<uint32_t>(from[2]) << 16) | (static_cast<uint32_t>(from[3]) << 24);
}

uint64_t readLittle64(const uint8_t *from) {
  return static_cast<uint64_t>(readLittle(from)) |
         (static_cast<uint64_t>(readLittle(from + 4)) << 32);
}

void writeLittle(uint8_t *to, uint32_t value) {
  for (unsigned at = 0; at < 4; ++at) {
    to[at] = static_cast<uint8_t>(value >> (8 * at));
  }
}

void writeLittle64(uint8_t *to, uint64_t value) {
  writeLittle(to, static_cast<uint32_t>(value));
  writeLittle(to + 4, static_cast<uint32_t>(value >> 32));
}

// Computed bitwise: it covers at most 17 KB once per disk, which a table would not repay.
uint32_t checksum(const uint8_t *from, size_t size) {
  uint32_t crc = 0xffffffff;
  for (size_t at = 0; at < size; ++at) {
    crc ^= from[at];
    for (unsigned bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xedb88320 & (0u - (crc & 1)));
    }
  }
  return ~crc;
}

// The first three fields are little-endian on disk and printed most significant byte first; the
// last two are printed in stored order.
std::string guidText(const uint8_t *guid) {
  static constexpr unsigned kOrder[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string text;
  for (unsigned at = 0; at < 16; ++at) {
    if ((at == 4) || (at == 6) || (at == 8) || (at == 10)) {
      text += '-';
    }
    auto byte = guid[kOrder[at]];
    text += kDigits[byte >> 4];
    text += kDigits[byte & 0xf];
  }
  return text;
}

bool headerChecks(const uint8_t *header, uint32_t blockSize) {
  if (memcmp(header, kGptSignature, kGptSignatureSize) != 0) {
    return false;
  }

  // The checksum covers the header with that field zeroed, so it is computed over a copy.
  auto headerSize = readLittle(header + kGptHeaderSizeOffset);
  if ((headerSize < kGptHeaderSize) || (headerSize > std::min<size_t>(blockSize, kRecordSize))) {
    return false;
  }
  uint8_t checked[kRecordSize];
  memcpy(checked, header, headerSize);
  memset(checked + kGptHeaderChecksumOffset, 0, sizeof(uint32_t));
  return checksum(checked, headerSize) == readLittle(header + kGptHeaderChecksumOffset);
}

bool checkHeader(const uint8_t *header, uint32_t blockSize, uint64_t diskBlocks, uint64_t at,
                 ArrayShape &shape) {
  if (!headerChecks(header, blockSize)) {
    return false;
  }

  shape.count = readLittle(header + kGptEntryCountOffset);
  shape.size = readLittle(header + kGptEntrySizeOffset);
  shape.block = readLittle64(header + kGptEntryBlockOffset);
  if ((readLittle64(header + kGptMyBlockOffset) != at) || !shape.count ||
      (shape.count > kGptMaxEntryCount) || (shape.size < kGptLastBlockOffset + sizeof(uint64_t)) ||
      (shape.size > kGptMaxEntrySize)) {
    return false;
  }

  // The primary's array follows it, and the backup's precedes it.
  auto blocks = shape.blocks(blockSize);
  return (at == kGptHeaderBlock) ? (shape.block == kGptHeaderBlock + 1)
                                 : ((at == diskBlocks - 1) && (shape.block + blocks <= at) &&
                                    (shape.block > kGptHeaderBlock + blocks));
}

bool checkArray(const uint8_t *header, const uint8_t *entries, const ArrayShape &shape) {
  return checksum(entries, shape.bytes()) == readLittle(header + kGptEntryChecksumOffset);
}

namespace {

// Fills in a header's checksum, over its recorded size with the field zeroed.
void seal(uint8_t *header) {
  memset(header + kGptHeaderChecksumOffset, 0, sizeof(uint32_t));
  writeLittle(header + kGptHeaderChecksumOffset,
              checksum(header, readLittle(header + kGptHeaderSizeOffset)));
}

// Writes `primary`, a header block that checks, as the copy at `at` whose partner is at
// `alternate`, with its array at `entries`.
void place(uint8_t *into, const uint8_t *primary, uint32_t blockSize, uint64_t at,
           uint64_t alternate, uint64_t entries) {
  memcpy(into, primary, blockSize);
  writeLittle64(into + kGptMyBlockOffset, at);
  writeLittle64(into + kGptAlternateBlockOffset, alternate);
  writeLittle64(into + kGptEntryBlockOffset, entries);
  seal(into);
}
} // namespace

bool takeDisk(uint8_t *front, uint8_t *back, uint32_t blockSize, uint64_t diskBlocks,
              const uint8_t fresh[16]) {
  auto *header = front + kGptHeaderBlock * blockSize;
  ArrayShape shape;
  if (!checkHeader(header, blockSize, diskBlocks, kGptHeaderBlock, shape)) {
    return false;
  }
  auto *entries = front + shape.block * blockSize;
  if (!checkArray(header, entries, shape)) {
    return false;
  }

  // The partition reaching furthest, which has to be the first-boot one: one after it would be
  // overlapped.
  uint8_t *last = nullptr;
  for (uint32_t index = 0; index < shape.count; ++index) {
    auto *entry = entries + static_cast<size_t>(index) * shape.size;
    if (std::all_of(entry, entry + kGptTypeSize, [](uint8_t byte) { return !byte; })) {
      continue;
    }
    if (!last ||
        (readLittle64(entry + kGptLastBlockOffset) > readLittle64(last + kGptLastBlockOffset))) {
      last = entry;
    }
  }
  if (!last || (guidText(last + kGptUniqueOffset) != kFirstBootGuid)) {
    return false;
  }

  // The backup array and header take the end of the disk; the partition ends on the last megabyte
  // boundary before them.
  auto arrayBlocks = shape.blocks(blockSize);
  if (diskBlocks < arrayBlocks + 2) {
    return false;
  }
  auto lastUsable = diskBlocks - 2 - arrayBlocks;
  auto alignment = std::max<uint64_t>(1, kPartitionAlignment / blockSize);
  auto end = (lastUsable + 1) / alignment * alignment;
  auto was = readLittle64(last + kGptLastBlockOffset);
  if (!end || (end - 1 <= was)) {
    return false;
  }

  writeLittle64(last + kGptLastBlockOffset, end - 1);
  memcpy(last + kGptUniqueOffset, fresh, 16);
  writeLittle64(header + kGptLastUsableOffset, lastUsable);
  writeLittle(header + kGptEntryChecksumOffset, checksum(entries, shape.bytes()));

  auto backupEntries = diskBlocks - 1 - arrayBlocks;
  memset(back, 0, (arrayBlocks + 1) * blockSize);
  memcpy(back, entries, shape.bytes());
  place(back + arrayBlocks * blockSize, header, blockSize, diskBlocks - 1, kGptHeaderBlock,
        backupEntries);
  writeLittle64(header + kGptAlternateBlockOffset, diskBlocks - 1);
  seal(header);

  // The protective entry covers the disk, saturated at what four bytes count.
  writeLittle(front + kProtectiveCountOffset,
              static_cast<uint32_t>(std::min<uint64_t>(diskBlocks - 1, 0xffffffff)));
  return true;
}

void restoreFront(uint8_t *front, const uint8_t *header, const uint8_t *entries,
                  const ArrayShape &shape, uint32_t blockSize, uint64_t diskBlocks) {
  place(front + kGptHeaderBlock * blockSize, header, blockSize, kGptHeaderBlock, diskBlocks - 1,
        kGptHeaderBlock + 1);
  auto arrayBlocks = shape.blocks(blockSize);
  memset(front + (kGptHeaderBlock + 1) * blockSize, 0, arrayBlocks * blockSize);
  memcpy(front + (kGptHeaderBlock + 1) * blockSize, entries, shape.bytes());
}
} // namespace desktop::volumes

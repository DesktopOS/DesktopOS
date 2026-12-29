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
#include <text/utf8.h>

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

namespace {

// Where each byte of a GUID's text is stored. The first three fields are little-endian on disk and
// printed most significant byte first; the last two are printed in stored order.
constexpr unsigned kGuidOrder[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
} // namespace

std::string guidText(const uint8_t *guid) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string text;
  for (unsigned at = 0; at < 16; ++at) {
    if ((at == 4) || (at == 6) || (at == 8) || (at == 10)) {
      text += '-';
    }
    auto byte = guid[kGuidOrder[at]];
    text += kDigits[byte >> 4];
    text += kDigits[byte & 0xf];
  }
  return text;
}

bool isAppleType(std::string_view type) { return type.ends_with("-11aa-aa11-00306543ecac"); }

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

// The protective entry covers the disk, saturated at what four bytes count.
void protect(uint8_t *record, uint64_t diskBlocks) {
  writeLittle(record + kProtectiveCountOffset,
              static_cast<uint32_t>(std::min<uint64_t>(diskBlocks - 1, 0xffffffff)));
}

// Completes a table whose array and header, in `front`, hold what they are to but for where its two
// copies are and their checksums, and writes the backup into `back`.
void finish(uint8_t *front, uint8_t *back, uint32_t blockSize, uint64_t diskBlocks,
            const ArrayShape &shape) {
  auto *header = front + kGptHeaderBlock * blockSize;
  const auto *entries = front + (kGptHeaderBlock + 1) * blockSize;
  auto arrayBlocks = shape.blocks(blockSize);
  writeLittle(header + kGptEntryChecksumOffset, checksum(entries, shape.bytes()));

  memset(back, 0, (arrayBlocks + 1) * blockSize);
  memcpy(back, entries, shape.bytes());
  place(back + arrayBlocks * blockSize, header, blockSize, diskBlocks - 1, kGptHeaderBlock,
        diskBlocks - 1 - arrayBlocks);
  writeLittle64(header + kGptMyBlockOffset, kGptHeaderBlock);
  writeLittle64(header + kGptAlternateBlockOffset, diskBlocks - 1);
  writeLittle64(header + kGptEntryBlockOffset, kGptHeaderBlock + 1);
  seal(header);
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
  finish(front, back, blockSize, diskBlocks, shape);
  protect(front, diskBlocks);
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

bool parseGuid(std::string_view text, uint8_t into[16]) {
  if (text.size() != 36) {
    return false;
  }
  size_t at = 0;
  for (unsigned index = 0; index < 16; ++index) {
    if (((index == 4) || (index == 6) || (index == 8) || (index == 10)) && (text[at++] != '-')) {
      return false;
    }
    uint8_t value = 0;
    for (unsigned digit = 0; digit < 2; ++digit) {
      auto character = text[at++];
      auto letter = static_cast<char>(character | 0x20);
      if ((character >= '0') && (character <= '9')) {
        value = static_cast<uint8_t>((value << 4) | (character - '0'));
      } else if ((letter >= 'a') && (letter <= 'f')) {
        value = static_cast<uint8_t>((value << 4) | (letter - 'a' + 10));
      } else {
        return false;
      }
    }
    into[kGuidOrder[index]] = value;
  }
  return true;
}

bool appendUtf16(std::string_view text, std::vector<uint8_t> &into) {
  if (!text::valid(text) || (text.find('\0') != std::string_view::npos)) {
    return false;
  }

  auto add = [&](uint32_t unit) {
    into.push_back(static_cast<uint8_t>(unit));
    into.push_back(static_cast<uint8_t>(unit >> 8));
  };
  for (size_t offset = 0; offset < text.size();) {
    auto character = static_cast<uint32_t>(text::next(text, offset));
    if (character < 0x10000) {
      add(character);
    } else {
      add(0xd800 + ((character - 0x10000) >> 10));
      add(0xdc00 + ((character - 0x10000) & 0x3ff));
    }
  }
  return true;
}

std::string utf16Text(const uint8_t *from, size_t units) {
  auto unit = [&](size_t at) -> uint32_t {
    return (at < units) ? from[2 * at] | static_cast<uint32_t>(from[2 * at + 1]) << 8 : 0;
  };

  std::string text;
  for (size_t at = 0; at < units; ++at) {
    char32_t character = unit(at);
    if ((character >= 0xd800) && (character < 0xdc00) && (unit(at + 1) >= 0xdc00) &&
        (unit(at + 1) < 0xe000)) {
      character = 0x10000 + ((character - 0xd800) << 10) + (unit(++at) - 0xdc00);
    }
    text::append(text, character);
  }
  return text;
}

bool encodeName(std::string_view name, uint8_t into[2 * kGptNameUnits]) {
  memset(into, 0, 2 * kGptNameUnits);
  std::vector<uint8_t> encoded;
  if (!appendUtf16(name, encoded) || (encoded.size() > 2 * kGptNameUnits)) {
    return false;
  }
  std::copy(encoded.begin(), encoded.end(), into);
  return true;
}

std::string decodeName(const uint8_t *from) {
  size_t units = 0;
  while ((units < kGptNameUnits) && (from[2 * units] || from[2 * units + 1])) {
    ++units;
  }
  return utf16Text(from, units);
}

namespace {

bool isUsed(const uint8_t *entry) {
  return std::any_of(entry, entry + kGptTypeSize, [](uint8_t byte) { return byte != 0; });
}

bool hasName(const ArrayShape &shape) { return shape.size >= kGptNameOffset + 2 * kGptNameUnits; }
} // namespace

std::vector<TableEntry> readEntries(const uint8_t *entries, const ArrayShape &shape) {
  std::vector<TableEntry> read;
  for (uint32_t index = 0; index < shape.count; ++index) {
    const auto *entry = entries + static_cast<size_t>(index) * shape.size;
    if (!isUsed(entry)) {
      continue;
    }
    TableEntry into;
    into.index = index;
    memcpy(into.type, entry, kGptTypeSize);
    memcpy(into.unique, entry + kGptUniqueOffset, sizeof(into.unique));
    into.first = readLittle64(entry + kGptFirstBlockOffset);
    auto last = readLittle64(entry + kGptLastBlockOffset);
    into.count = (last < into.first) ? 0 : last - into.first + 1;
    if (hasName(shape)) {
      into.name = decodeName(entry + kGptNameOffset);
    }
    read.push_back(std::move(into));
  }
  return read;
}

namespace {

// Between the front's array and the back's, from no sooner than `first`.
Usable between(uint64_t first, uint64_t arrayBlocks, uint64_t diskBlocks) {
  Usable range{std::max(first, kGptHeaderBlock + 1 + arrayBlocks), 0};
  if (diskBlocks > range.first + arrayBlocks + 1) {
    range.end = diskBlocks - 1 - arrayBlocks;
  }
  return range.end ? range : Usable{};
}

constexpr ArrayShape kNewArray{kGptMaxEntryCount, kGptMaxEntrySize, kGptHeaderBlock + 1};
} // namespace

Usable usable(uint32_t blockSize, uint64_t diskBlocks) {
  return between(0, kNewArray.blocks(blockSize), diskBlocks);
}

Usable usable(const uint8_t *header, const ArrayShape &shape, uint32_t blockSize,
              uint64_t diskBlocks) {
  return between(readLittle64(header + kGptFirstUsableOffset), shape.blocks(blockSize), diskBlocks);
}

const char *problemText(LayoutProblem problem) {
  switch (problem) {
  case LayoutProblem::kNone:
    return "nothing is wrong with it";
  case LayoutProblem::kNoTable:
    return "the disk has no partition table that can be changed";
  case LayoutProblem::kAmbiguous:
    return "two partitions have the same unique GUID";
  case LayoutProblem::kNoType:
    return "a partition has no type";
  case LayoutProblem::kTooMany:
    return "the table has no room for that many partitions";
  case LayoutProblem::kName:
    return "a partition's name is too long, or not UTF-8";
  case LayoutProblem::kMoved:
    return "a partition would start somewhere else";
  case LayoutProblem::kShorter:
    return "a partition would be shorter";
  case LayoutProblem::kOutside:
    return "a partition is empty, or reaches outside the disk";
  case LayoutProblem::kOverlap:
    return "two partitions overlap";
  }
  return "it is not understood";
}

LayoutProblem layOut(uint8_t *front, uint8_t *back, uint32_t blockSize, uint64_t diskBlocks,
                     const std::vector<TableEntry> &wanted, const uint8_t *disk,
                     uint64_t &arrayBlocks) {
  auto *header = front + kGptHeaderBlock * blockSize;
  auto *entries = front + (kGptHeaderBlock + 1) * blockSize;
  auto shape = kNewArray;
  if (!disk && (!checkHeader(header, blockSize, diskBlocks, kGptHeaderBlock, shape) ||
                !checkArray(header, entries, shape) || !hasName(shape))) {
    return LayoutProblem::kNoTable;
  }
  arrayBlocks = shape.blocks(blockSize);
  auto range = disk ? usable(blockSize, diskBlocks) : usable(header, shape, blockSize, diskBlocks);
  if (!range.end) {
    return LayoutProblem::kNoTable;
  }
  if (wanted.size() > shape.count) {
    return LayoutProblem::kTooMany;
  }

  // The new array, made apart, so `front` is changed only once everything is found to be right.
  std::vector<uint8_t> was(shape.bytes());
  if (!disk) {
    memcpy(was.data(), entries, was.size());
  }
  std::vector<uint8_t> array(shape.bytes());
  auto at = [&](std::vector<uint8_t> &of, size_t index) { return of.data() + index * shape.size; };
  auto placed = std::vector<bool>(wanted.size());
  for (uint32_t index = 0; index < shape.count; ++index) {
    const auto *old = at(was, index);
    if (!isUsed(old)) {
      continue;
    }
    for (size_t which = 0; which < wanted.size(); ++which) {
      const auto &entry = wanted[which];
      if (memcmp(old + kGptUniqueOffset, entry.unique, sizeof(entry.unique))) {
        continue;
      }
      if (placed[which]) {
        return LayoutProblem::kAmbiguous;
      }
      if (entry.first != readLittle64(old + kGptFirstBlockOffset)) {
        return LayoutProblem::kMoved;
      }
      if (entry.first + entry.count - 1 < readLittle64(old + kGptLastBlockOffset)) {
        return LayoutProblem::kShorter;
      }
      placed[which] = true;
      memcpy(at(array, index), old, shape.size);
    }
  }

  // Each wanted partition into its entry, the new ones in the first entries free.
  for (size_t which = 0; which < wanted.size(); ++which) {
    const auto &entry = wanted[which];
    if (!isUsed(entry.type)) {
      return LayoutProblem::kNoType;
    }
    if (!entry.count || (entry.first < range.first) || (entry.first >= range.end) ||
        (entry.count > range.end - entry.first)) {
      return LayoutProblem::kOutside;
    }
    for (size_t other = 0; other < which; ++other) {
      if (!memcmp(wanted[other].unique, entry.unique, sizeof(entry.unique))) {
        return LayoutProblem::kAmbiguous;
      }
      if ((entry.first < wanted[other].first + wanted[other].count) &&
          (wanted[other].first < entry.first + entry.count)) {
        return LayoutProblem::kOverlap;
      }
    }

    uint8_t *into = nullptr;
    for (uint32_t index = 0; !into && (index < shape.count); ++index) {
      auto *candidate = at(array, index);
      auto mine = placed[which] && isUsed(candidate) &&
                  !memcmp(candidate + kGptUniqueOffset, entry.unique, sizeof(entry.unique));
      if (mine || (!placed[which] && !isUsed(candidate))) {
        into = candidate;
      }
    }
    if (!into) {
      return LayoutProblem::kTooMany;
    }
    memcpy(into, entry.type, kGptTypeSize);
    memcpy(into + kGptUniqueOffset, entry.unique, sizeof(entry.unique));
    writeLittle64(into + kGptFirstBlockOffset, entry.first);
    writeLittle64(into + kGptLastBlockOffset, entry.first + entry.count - 1);
    if (!encodeName(entry.name, into + kGptNameOffset)) {
      return LayoutProblem::kName;
    }
  }

  if (disk) {
    memset(front, 0, (kGptHeaderBlock + 1 + arrayBlocks) * blockSize);
    front[kProtectiveEntryOffset + 1] = 0x00;
    front[kProtectiveEntryOffset + 2] = 0x02;
    front[kProtectiveEntryOffset + kTypeOffset] = kTypeProtective;
    front[kProtectiveEntryOffset + 5] = front[kProtectiveEntryOffset + 6] =
        front[kProtectiveEntryOffset + 7] = 0xff;
    writeLittle(front + kProtectiveEntryOffset + 8, 1);
    front[kSignatureOffset] = 0x55;
    front[kSignatureOffset + 1] = 0xaa;
    memcpy(header, kGptSignature, kGptSignatureSize);
    writeLittle(header + kGptRevisionOffset, kGptRevision);
    writeLittle(header + kGptHeaderSizeOffset, kGptHeaderSize);
    writeLittle64(header + kGptFirstUsableOffset, range.first);
    memcpy(header + kGptDiskGuidOffset, disk, 16);
    writeLittle(header + kGptEntryCountOffset, shape.count);
    writeLittle(header + kGptEntrySizeOffset, shape.size);
  }
  memcpy(entries, array.data(), array.size());
  writeLittle64(header + kGptLastUsableOffset, range.end - 1);
  finish(front, back, blockSize, diskBlocks, shape);
  protect(front, diskBlocks);
  return LayoutProblem::kNone;
}
} // namespace desktop::volumes

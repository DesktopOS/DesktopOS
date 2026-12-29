/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GUID partition tables
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// What the partition layer writes to a GUID partition table: the layout a program asks for, a
// first-boot image's last partition taking the rest of the disk it was written to, and a primary
// table made again from the backup at the disk's end. Kept apart from the service, which reads and
// writes the blocks, so the rules can be tested on the build machine
// (services/volumes/guidtable_test.cpp). See services/storage.md#partitioning-a-disk and
// #a-first-boot.
namespace desktop::volumes {

// The unique GUID of a partition that takes the rest of its disk the first time the system finds
// it, as the build gives the data volume's partition on a disk image (tools/gpt.py's
// GPT_FIRST_BOOT). Taking the disk gives it a random one in its place.
inline constexpr const char *kFirstBootGuid = "7b1b55ce-913a-474c-b991-946c57f7f26e";

// Within a GPT header.
inline constexpr size_t kGptHeaderSize = 92;
inline constexpr size_t kGptSignatureSize = 8;
inline constexpr uint8_t kGptSignature[kGptSignatureSize] = {'E', 'F', 'I', ' ',
                                                             'P', 'A', 'R', 'T'};
inline constexpr uint32_t kGptRevision = 0x00010000;
inline constexpr size_t kGptRevisionOffset = 8;
inline constexpr size_t kGptHeaderSizeOffset = 12;
inline constexpr size_t kGptHeaderChecksumOffset = 16;
inline constexpr size_t kGptMyBlockOffset = 24;
inline constexpr size_t kGptAlternateBlockOffset = 32;
inline constexpr size_t kGptFirstUsableOffset = 40;
inline constexpr size_t kGptLastUsableOffset = 48;
inline constexpr size_t kGptDiskGuidOffset = 56;
inline constexpr size_t kGptEntryBlockOffset = 72;
inline constexpr size_t kGptEntryCountOffset = 80;
inline constexpr size_t kGptEntrySizeOffset = 84;
inline constexpr size_t kGptEntryChecksumOffset = 88;

// Within an entry.
inline constexpr size_t kGptTypeSize = 16;
inline constexpr size_t kGptUniqueOffset = 16;
inline constexpr size_t kGptFirstBlockOffset = 32;
inline constexpr size_t kGptLastBlockOffset = 40;
inline constexpr size_t kGptNameOffset = 56;
inline constexpr size_t kGptNameUnits = 36;

// Only the standard layout is read: the primary header in block 1 and its array from block 2, of
// at most 128 entries of at most 128 bytes, so the array is at most 16 KB.
inline constexpr uint64_t kGptHeaderBlock = 1;
inline constexpr uint32_t kGptMaxEntryCount = 128;
inline constexpr uint32_t kGptMaxEntrySize = 128;

// The MBR, in the first 512 bytes of block 0, and its protective entry's length in blocks.
inline constexpr size_t kRecordSize = 512;
inline constexpr size_t kProtectiveEntryOffset = 446;
inline constexpr size_t kProtectiveCountOffset = kProtectiveEntryOffset + 12;

// The MBR's signature, in its last two bytes, and the type of a protective entry: one entry
// covering the disk, so a tool that only understands MBR sees no free space.
inline constexpr size_t kSignatureOffset = 510;
inline constexpr size_t kTypeOffset = 4;
inline constexpr uint8_t kTypeProtective = 0xee;

// Partitions end on a megabyte boundary, as every partitioning tool places them, and flash
// devices that erase in blocks of that size write faster for.
inline constexpr uint64_t kPartitionAlignment = 1024 * 1024;

uint32_t readLittle(const uint8_t *from);
uint64_t readLittle64(const uint8_t *from);
void writeLittle(uint8_t *to, uint32_t value);
void writeLittle64(uint8_t *to, uint64_t value);

// The standard CRC-32 a GPT uses for its header and entry array.
uint32_t checksum(const uint8_t *from, size_t size);

// A GUID as a GPT stores it, in the canonical lowercase form Linux prints.
std::string guidText(const uint8_t *guid);

// Whether a partition's type, in that form, is one of Apple's: APFS's container, the containers an
// Apple silicon Mac starts from and recovers with, HFS Plus and the others it has given out, which
// all end alike. Nothing here changes such a partition, or the table of a disk that has one, since
// a Mac whose own are damaged may not start (services/storage.md#a-macs-disk).
bool isAppleType(std::string_view type);

// How the entry array a header names is laid out: blocks it takes, and its size in bytes.
struct ArrayShape {
  uint32_t count = 0;
  uint32_t size = 0;
  uint64_t block = 0;

  size_t bytes() const { return static_cast<size_t>(count) * size; }
  uint64_t blocks(uint32_t blockSize) const { return (bytes() + blockSize - 1) / blockSize; }
};

// Whether `header` (a block) is a GPT header whose own checksum checks, whatever its layout.
bool headerChecks(const uint8_t *header, uint32_t blockSize);

// Whether `header` (a block) is a GPT header that checks, of a layout this reads, at `at` on a disk
// of `diskBlocks` blocks of `blockSize` bytes, and if so how its array is laid out. Its array's
// checksum is checkArray's.
bool checkHeader(const uint8_t *header, uint32_t blockSize, uint64_t diskBlocks, uint64_t at,
                 ArrayShape &shape);

// Whether `entries` match the checksum `header` records for them.
bool checkArray(const uint8_t *header, const uint8_t *entries, const ArrayShape &shape);

// A GPT's two copies as written to a disk: the front, which is the MBR in block 0, the primary
// header in block 1 and the array from block 2, and the back, which is the array followed by the
// backup header in the disk's last block. `front` is (2 + arrayBlocks) blocks and `back`
// (arrayBlocks + 1).
//
// Takes the disk for a first-boot partition: when the partition reaching furthest on the disk has
// the unique GUID kFirstBootGuid, and the last megabyte boundary before the disk's backup table is
// past its end, writes into `front` a table in which it ends there, under the unique GUID `fresh`,
// with the protective MBR's length the disk's, and into `back` the backup copy of the table. False,
// having changed nothing, otherwise, and if `front` holds no primary table that checks.
bool takeDisk(uint8_t *front, uint8_t *back, uint32_t blockSize, uint64_t diskBlocks,
              const uint8_t fresh[16]);

// Makes the primary copy from a backup header that checks, at the disk's last block, and its
// array: `front` gets the primary header in block 1 and the array from block 2, and its block 0 is
// left as it is. For a primary that is damaged: one whose header checks (headerChecks) but whose
// layout this does not read is another tool's, and is left alone.
void restoreFront(uint8_t *front, const uint8_t *header, const uint8_t *entries,
                  const ArrayShape &shape, uint32_t blockSize, uint64_t diskBlocks);

// One partition of a table. A GUID is as a GPT stores it.
struct TableEntry {
  uint8_t type[16] = {};
  uint8_t unique[16] = {};
  uint64_t first = 0;
  uint64_t count = 0;

  // As UTF-8, from at most kGptNameUnits units of UTF-16.
  std::string name;

  // Its place in the array, as readEntries() found it, which layOut() does not read.
  uint32_t index = 0;
};

// Adds text to `into` as UTF-16LE. False, for text that is not UTF-8 or has a zero in it.
bool appendUtf16(std::string_view text, std::vector<uint8_t> &into);

// UTF-8 from `units` units of UTF-16LE. An unpaired surrogate is read as U+FFFD.
std::string utf16Text(const uint8_t *from, size_t units);

// Reads a GUID in canonical form, in either case, into the form a GPT stores it in.
bool parseGuid(std::string_view text, uint8_t into[16]);

// A partition's name as an entry stores it, and back. False for a name that is not UTF-8, or is
// longer than an entry holds.
bool encodeName(std::string_view name, uint8_t into[2 * kGptNameUnits]);
std::string decodeName(const uint8_t *from);

// The partitions of a table whose header and array check, in the array's order.
std::vector<TableEntry> readEntries(const uint8_t *entries, const ArrayShape &shape);

// The blocks a disk's partitions can take, [first, end): those of the table whose header is
// `header` and shape `shape`, or without one those of a new table, as layOut() makes it. Empty for
// a disk too small.
struct Usable {
  uint64_t first = 0;
  uint64_t end = 0;
};
Usable usable(uint32_t blockSize, uint64_t diskBlocks);
Usable usable(const uint8_t *header, const ArrayShape &shape, uint32_t blockSize,
              uint64_t diskBlocks);

// Why a layout is not one layOut() writes.
enum class LayoutProblem {
  kNone,

  // The disk is too small for a table, or has none that checks to change.
  kNoTable,

  // Two partitions have one unique GUID, so which is meant cannot be told.
  kAmbiguous,

  // A partition has no type, or more are asked for than the table holds.
  kNoType,
  kTooMany,

  // A name is not UTF-8, or is longer than an entry holds.
  kName,

  // A partition the table has would start elsewhere, or end sooner.
  kMoved,
  kShorter,

  // A partition is empty, reaches outside the blocks partitions can take, or overlaps another.
  kOutside,
  kOverlap,
};
const char *problemText(LayoutProblem problem);

// Writes into `front` and `back`, laid out as for takeDisk(), a table with exactly the partitions
// `wanted`. One the table in `front` already has, by its unique GUID, keeps its place in the array,
// which is the number another system knows it by, and its attributes; it has to start where it did
// and be no shorter. Its type, its name and its end may change. The others are new.
//
// With `disk`, a GUID, the table is a new one for the whole disk, whatever is in `front`, and each
// partition is new. `back` has room for the largest array. `arrayBlocks` receives how many blocks
// the array takes in each.
LayoutProblem layOut(uint8_t *front, uint8_t *back, uint32_t blockSize, uint64_t diskBlocks,
                     const std::vector<TableEntry> &wanted, const uint8_t *disk,
                     uint64_t &arrayBlocks);
} // namespace desktop::volumes

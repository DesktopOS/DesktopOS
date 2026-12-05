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

// What the partition layer writes to a GUID partition table: a first-boot image's last partition
// taking the rest of the disk it was written to, and a primary table made again from the backup at
// the disk's end. Kept apart from the service, which reads and writes the blocks, so the rules can
// be tested on the build machine (services/volumes/guidtable_test.cpp). See
// services/storage.md#a-first-boot.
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
inline constexpr size_t kGptHeaderSizeOffset = 12;
inline constexpr size_t kGptHeaderChecksumOffset = 16;
inline constexpr size_t kGptMyBlockOffset = 24;
inline constexpr size_t kGptAlternateBlockOffset = 32;
inline constexpr size_t kGptLastUsableOffset = 48;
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
// at most 128 entries of at most 128 bytes, so the array is at most 16 KiB.
inline constexpr uint64_t kGptHeaderBlock = 1;
inline constexpr uint32_t kGptMaxEntryCount = 128;
inline constexpr uint32_t kGptMaxEntrySize = 128;

// The MBR, in the first 512 bytes of block 0, and its protective entry's length in blocks.
inline constexpr size_t kRecordSize = 512;
inline constexpr size_t kProtectiveEntryOffset = 446;
inline constexpr size_t kProtectiveCountOffset = kProtectiveEntryOffset + 12;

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
} // namespace desktop::volumes

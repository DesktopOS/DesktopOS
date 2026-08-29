/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#include "desktopfs.h"

#include <string.h>

namespace desktop::filesystem::desktopfs {
namespace {

// Everything on this volume is little-endian and read a byte at a time, which is what makes the
// reads independent of this machine's own order and of any alignment the buffer happens to have.
uint16_t read16(const uint8_t *at) {
  return static_cast<uint16_t>(at[0]) | static_cast<uint16_t>(static_cast<uint16_t>(at[1]) << 8);
}

uint32_t read32(const uint8_t *at) {
  return static_cast<uint32_t>(at[0]) | (static_cast<uint32_t>(at[1]) << 8) |
         (static_cast<uint32_t>(at[2]) << 16) | (static_cast<uint32_t>(at[3]) << 24);
}

uint64_t read64(const uint8_t *at) {
  return static_cast<uint64_t>(read32(at)) | (static_cast<uint64_t>(read32(at + 4)) << 32);
}

constexpr uint64_t kPrime1 = 0x9e3779b185ebca87ull;
constexpr uint64_t kPrime2 = 0xc2b2ae3d27d4eb4full;
constexpr uint64_t kPrime3 = 0x165667b19e3779f9ull;
constexpr uint64_t kPrime4 = 0x85ebca77c2b2ae63ull;
constexpr uint64_t kPrime5 = 0x27d4eb2f165667c5ull;

uint64_t rotate(uint64_t value, unsigned count) {
  return (value << count) | (value >> (64 - count));
}

uint64_t mix(uint64_t accumulator, uint64_t lane) {
  return rotate(accumulator + lane * kPrime2, 31) * kPrime1;
}

uint64_t merge(uint64_t accumulator, uint64_t lane) {
  return (accumulator ^ mix(0, lane)) * kPrime1 + kPrime4;
}

// Where the fields are. Written out rather than declared as a packed struct so that the layout is
// one list that can be read against tools/desktopfs.py rather than something a compiler decides.
constexpr size_t kSuperMagic = 0;
constexpr size_t kSuperVersion = 8;
constexpr size_t kSuperBlockSize = 12;
constexpr size_t kSuperBlockCount = 16;
constexpr size_t kSuperUuid = 24;
constexpr size_t kSuperLabel = 40;
constexpr size_t kSuperCheckpointFirst = 104;
constexpr size_t kSuperCheckpointCount = 108;
constexpr size_t kSuperChecksum = 112;
constexpr size_t kSuperSize = 120;

constexpr size_t kCheckGeneration = 0;
constexpr size_t kCheckChecksum = 8;
constexpr size_t kCheckNextObject = 16;
constexpr size_t kCheckBlocksUsed = 24;
constexpr size_t kCheckTable = 32;
constexpr size_t kCheckSnapshots = 96;
constexpr size_t kCheckTime = 104;

constexpr size_t kHeaderType = 0;
constexpr size_t kHeaderFlags = 2;
constexpr size_t kHeaderLevels = 4;
constexpr size_t kHeaderSize = 8;
constexpr size_t kHeaderModified = 16;
constexpr size_t kHeaderCreated = 24;
constexpr size_t kHeaderRootBlock = 32;
constexpr size_t kHeaderRootHash = 40;

constexpr size_t kSnapshotGeneration = 0;
constexpr size_t kSnapshotTime = 8;
constexpr size_t kSnapshotTable = 16;
constexpr size_t kSnapshotNameLength = 80;
constexpr size_t kSnapshotName = 88;
static_assert(kSnapshotName + kMaximumSnapshotName <= kSnapshotRecordSize);

constexpr size_t kRecordObject = 0;
constexpr size_t kRecordLength = 8;
constexpr size_t kRecordNameLength = 12;
constexpr size_t kRecordType = 14;
constexpr size_t kRecordFlags = 15;

// The hash of a block with one eight-byte field taken to be zero, which is how a structure that
// carries its own checksum is checked.
uint64_t checksumExcept(const uint8_t *block, size_t at) {
  uint8_t copy[kBlockSize];
  memcpy(copy, block, kBlockSize);
  memset(copy + at, 0, 8);
  return checksum(copy, kBlockSize);
}

// A hexadecimal rendering of the volume's UUID, which is what identifier() answers with. Formatted
// here rather than with a printf so that this file keeps to bytes.
std::string formatUuid(const uint8_t *at) {
  static constexpr char kDigits[] = "0123456789abcdef";
  static constexpr unsigned kDashes[] = {4, 6, 8, 10};

  std::string text;
  text.reserve(36);

  for (unsigned index = 0; index < 16; ++index) {
    for (unsigned dash : kDashes) {
      if (index == dash) {
        text.push_back('-');
      }
    }

    text.push_back(kDigits[at[index] >> 4]);
    text.push_back(kDigits[at[index] & 0xf]);
  }

  return text;
}
} // namespace

uint64_t checksum(const uint8_t *data, size_t length) {
  uint64_t result = 0;
  size_t at = 0;

  if (length >= 32) {
    uint64_t v1 = kPrime1 + kPrime2;
    uint64_t v2 = kPrime2;
    uint64_t v3 = 0;
    uint64_t v4 = 0 - kPrime1;

    for (; at + 32 <= length; at += 32) {
      v1 = mix(v1, read64(data + at));
      v2 = mix(v2, read64(data + at + 8));
      v3 = mix(v3, read64(data + at + 16));
      v4 = mix(v4, read64(data + at + 24));
    }

    result = rotate(v1, 1) + rotate(v2, 7) + rotate(v3, 12) + rotate(v4, 18);
    result = merge(result, v1);
    result = merge(result, v2);
    result = merge(result, v3);
    result = merge(result, v4);
  } else {
    result = kPrime5;
  }

  result += length;

  for (; at + 8 <= length; at += 8) {
    result = rotate(result ^ mix(0, read64(data + at)), 27) * kPrime1 + kPrime4;
  }

  if (at + 4 <= length) {
    result = rotate(result ^ (read32(data + at) * kPrime1), 23) * kPrime2 + kPrime3;
    at += 4;
  }

  for (; at < length; ++at) {
    result = rotate(result ^ (data[at] * kPrime5), 11) * kPrime1;
  }

  result ^= result >> 33;
  result *= kPrime2;
  result ^= result >> 29;
  result *= kPrime3;
  result ^= result >> 32;
  return result;
}

bool levelsHold(uint32_t levels, uint64_t blocks) {
  if (levels > kMaximumLevels) {
    return false;
  }

  if (!levels) {
    return blocks <= 1;
  }

  // Written as a shift with a ceiling rather than as a product, because the product overflows at
  // the depth this refuses and would then compare as though it fitted.
  unsigned shift = kFanoutShift * levels;
  if (shift >= 64) {
    return true;
  }

  return blocks <= (uint64_t{1} << shift);
}

bool readSuperblock(const uint8_t *block, Superblock &into) {
  if (memcmp(block + kSuperMagic, kMagic, sizeof(kMagic)) != 0) {
    return false;
  }

  if ((read32(block + kSuperVersion) != kVersion) ||
      (read32(block + kSuperBlockSize) != kBlockSize)) {
    return false;
  }

  if (checksumExcept(block, kSuperChecksum) != read64(block + kSuperChecksum)) {
    return false;
  }

  into.blockCount = read64(block + kSuperBlockCount);
  into.checkpointFirst = read32(block + kSuperCheckpointFirst);
  into.checkpointCount = read32(block + kSuperCheckpointCount);

  if (!into.blockCount || !into.checkpointCount) {
    return false;
  }

  // The slots have to be inside the volume and past the superblock, since a mount reads them by
  // these numbers before it has anything else to check them against.
  if ((into.checkpointFirst == kSuperblockBlock) ||
      (into.checkpointCount > into.blockCount - into.checkpointFirst)) {
    return false;
  }

  const auto *label = block + kSuperLabel;
  size_t length = 0;
  while ((length < kLabelSize) && label[length]) {
    ++length;
  }

  into.label.assign(reinterpret_cast<const char *>(label), length);
  into.identifier = "desktopfs:" + formatUuid(block + kSuperUuid);

  static_assert(kSuperSize <= kBlockSize);
  return true;
}

bool readObjectHeader(const uint8_t *at, ObjectHeader &into) {
  into.type = read16(at + kHeaderType);
  into.flags = read16(at + kHeaderFlags);
  into.levels = read32(at + kHeaderLevels);
  into.size = read64(at + kHeaderSize);
  into.modified = read64(at + kHeaderModified);
  into.created = read64(at + kHeaderCreated);
  into.root.block = read64(at + kHeaderRootBlock);
  into.root.hash = read64(at + kHeaderRootHash);

  if ((into.type != kTypeFile) && (into.type != kTypeDirectory) && (into.type != kTypeSymlink)) {
    return false;
  }

  return levelsHold(into.levels, into.blocks());
}

bool readCheckpoint(const uint8_t *block, Checkpoint &into) {
  into.generation = read64(block + kCheckGeneration);

  // A slot that was never written, which is not a fault: a fresh volume has one checkpoint and
  // three of these.
  if (!into.generation) {
    return false;
  }

  if (checksumExcept(block, kCheckChecksum) != read64(block + kCheckChecksum)) {
    return false;
  }

  into.nextObject = read64(block + kCheckNextObject);
  into.blocksUsed = read64(block + kCheckBlocksUsed);
  into.snapshotTable = read64(block + kCheckSnapshots);
  into.time = read64(block + kCheckTime);

  return readObjectHeader(block + kCheckTable, into.table);
}

namespace {

void write16(uint8_t *at, uint16_t value) {
  at[0] = static_cast<uint8_t>(value);
  at[1] = static_cast<uint8_t>(value >> 8);
}

void write32(uint8_t *at, uint32_t value) {
  for (unsigned byte = 0; byte < 4; ++byte) {
    at[byte] = static_cast<uint8_t>(value >> (8 * byte));
  }
}

void write64(uint8_t *at, uint64_t value) {
  for (unsigned byte = 0; byte < 8; ++byte) {
    at[byte] = static_cast<uint8_t>(value >> (8 * byte));
  }
}
} // namespace

void writeObjectHeader(uint8_t *at, const ObjectHeader &from) {
  memset(at, 0, kObjectHeaderSize);
  write16(at + kHeaderType, from.type);
  write16(at + kHeaderFlags, from.flags);
  write32(at + kHeaderLevels, from.levels);
  write64(at + kHeaderSize, from.size);
  write64(at + kHeaderModified, from.modified);
  write64(at + kHeaderCreated, from.created);
  write64(at + kHeaderRootBlock, from.root.block);
  write64(at + kHeaderRootHash, from.root.hash);
}

void writeCheckpoint(uint8_t *block, const Checkpoint &from) {
  memset(block, 0, kBlockSize);
  write64(block + kCheckGeneration, from.generation);
  write64(block + kCheckNextObject, from.nextObject);
  write64(block + kCheckBlocksUsed, from.blocksUsed);
  writeObjectHeader(block + kCheckTable, from.table);
  write64(block + kCheckSnapshots, from.snapshotTable);
  write64(block + kCheckTime, from.time);

  // Over the block with the field itself zero, which is where it already is.
  write64(block + kCheckChecksum, checksum(block, kBlockSize));
}

bool readSnapshot(const uint8_t *at, Snapshot &into) {
  into.generation = read64(at + kSnapshotGeneration);
  if (!into.generation) {
    return false;
  }

  auto length = read16(at + kSnapshotNameLength);
  if (!length || (length > kMaximumSnapshotName)) {
    return false;
  }

  into.time = read64(at + kSnapshotTime);
  into.name.assign(reinterpret_cast<const char *>(at + kSnapshotName), length);
  return readObjectHeader(at + kSnapshotTable, into.table);
}

void writeSnapshot(uint8_t *at, const Snapshot &from) {
  memset(at, 0, kSnapshotRecordSize);
  write64(at + kSnapshotGeneration, from.generation);
  write64(at + kSnapshotTime, from.time);
  writeObjectHeader(at + kSnapshotTable, from.table);
  write16(at + kSnapshotNameLength, static_cast<uint16_t>(from.name.size()));
  memcpy(at + kSnapshotName, from.name.data(),
         from.name.size() < kMaximumSnapshotName ? from.name.size() : kMaximumSnapshotName);
}

Pointer readPointer(const uint8_t *block, uint32_t slot) {
  const auto *at = block + static_cast<size_t>(slot) * kPointerSize;
  return {read64(at), read64(at + 8)};
}

bool readRecord(const uint8_t *block, size_t &offset, Record &into) {
  if (offset + kDirectoryRecordSize > kBlockSize) {
    return false;
  }

  const auto *at = block + offset;
  auto length = read32(at + kRecordLength);
  if (!length) {
    return false;
  }

  auto nameLength = read16(at + kRecordNameLength);
  if ((length < kDirectoryRecordSize + nameLength) || (length % 8) ||
      (offset + length > kBlockSize)) {
    return false;
  }

  into.object = read64(at + kRecordObject);
  into.length = length;
  into.type = at[kRecordType];
  into.flags = at[kRecordFlags];
  into.name.assign(reinterpret_cast<const char *>(at + kDirectoryRecordSize), nameLength);

  offset += length;
  return true;
}
} // namespace desktop::filesystem::desktopfs

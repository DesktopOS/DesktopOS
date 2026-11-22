/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#include "desktopfs.h"

#include <string.h>

namespace desktop::filesystem::desktopfs {
namespace {

// Everything on the volume is little-endian and read a byte at a time, independent of this
// machine's byte order and of buffer alignment.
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

// Field offsets, written out rather than as a packed struct so the layout is one list that can be
// compared with tools/desktopfs.py rather than something the compiler decides.
constexpr size_t kSuperMagic = 0;
constexpr size_t kSuperVersion = 8;
constexpr size_t kSuperBlockSize = 12;
constexpr size_t kSuperBlockCount = 16;
constexpr size_t kSuperUuid = 24;
constexpr size_t kSuperLabel = 40;
constexpr size_t kSuperCheckpointFirst = 104;
constexpr size_t kSuperCheckpointCount = 108;
constexpr size_t kSuperChecksum = kSuperChecksumOffset;
constexpr size_t kSuperDigest = kSuperDigestOffset;
constexpr size_t kSuperSize = kSuperDigest + kDigestSize;

constexpr size_t kCheckGeneration = 0;
constexpr size_t kCheckChecksum = 8;
constexpr size_t kCheckNextObject = 16;
constexpr size_t kCheckBlocksUsed = 24;
constexpr size_t kCheckTime = 32;
constexpr size_t kCheckLog = 40;
constexpr size_t kCheckFlags = 48;
constexpr size_t kCheckTable = 64;
constexpr size_t kCheckMap = 128;
constexpr size_t kCheckSnapshots = 192;
constexpr size_t kCheckDead = 256;

constexpr size_t kHeaderType = 0;
constexpr size_t kHeaderFlags = 2;
constexpr size_t kHeaderLevels = 4;
constexpr size_t kHeaderSize = 8;
constexpr size_t kHeaderModified = 16;
constexpr size_t kHeaderCreated = 24;
constexpr size_t kHeaderStored = 32;

// The root pointer, without the reserved eight bytes a node's pointers have.
constexpr size_t kHeaderRootBlock = 40;
constexpr size_t kHeaderRootHash = 48;
constexpr size_t kHeaderRootBirth = 56;
static_assert(kHeaderRootBirth + 8 == kObjectHeaderSize);

constexpr size_t kPointerBlock = 0;
constexpr size_t kPointerHash = 8;
constexpr size_t kPointerBirth = 16;

constexpr size_t kFreedBlock = 0;
constexpr size_t kFreedBirth = 8;

constexpr size_t kSnapshotGeneration = 0;
constexpr size_t kSnapshotTime = 8;
constexpr size_t kSnapshotNameLength = 16;
constexpr size_t kSnapshotTable = 64;
constexpr size_t kSnapshotDead = 128;
constexpr size_t kSnapshotName = 192;
static_assert(kSnapshotName + kMaximumSnapshotName <= kSnapshotRecordSize);

constexpr size_t kRecordObject = 0;
constexpr size_t kRecordLength = 8;
constexpr size_t kRecordNameLength = 12;
constexpr size_t kRecordType = 14;
constexpr size_t kRecordFlags = 15;

// The hash of a block with one 8-byte field treated as zero, for checking structures that contain
// their own checksum.
uint64_t checksumExcept(const uint8_t *block, size_t at) {
  uint8_t copy[kBlockSize];
  memcpy(copy, block, kBlockSize);
  memset(copy + at, 0, 8);
  return checksum(copy, kBlockSize);
}

// The volume UUID in hexadecimal, as identifier() returns it. Formatted here rather than with
// printf so this file only deals in bytes.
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

namespace {

// The SHA-256 round constants: the first 32 bits of the fractional parts of the cube roots of the
// first 64 primes.
constexpr uint32_t kRounds[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

uint32_t turn(uint32_t value, unsigned count) { return (value >> count) | (value << (32 - count)); }
} // namespace

Digest::Digest()
    : state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
             0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19} {}

void Digest::block(const uint8_t *at) {
  uint32_t words[64];
  for (unsigned index = 0; index < 16; ++index) {
    // Big-endian, unlike everything else here, as the specification requires.
    words[index] = (static_cast<uint32_t>(at[index * 4]) << 24) |
                   (static_cast<uint32_t>(at[index * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(at[index * 4 + 2]) << 8) |
                   static_cast<uint32_t>(at[index * 4 + 3]);
  }

  for (unsigned index = 16; index < 64; ++index) {
    auto low = words[index - 15];
    auto high = words[index - 2];
    auto mixLow = turn(low, 7) ^ turn(low, 18) ^ (low >> 3);
    auto mixHigh = turn(high, 17) ^ turn(high, 19) ^ (high >> 10);
    words[index] = words[index - 16] + mixLow + words[index - 7] + mixHigh;
  }

  auto a = state_[0];
  auto b = state_[1];
  auto c = state_[2];
  auto d = state_[3];
  auto e = state_[4];
  auto f = state_[5];
  auto g = state_[6];
  auto h = state_[7];

  for (unsigned index = 0; index < 64; ++index) {
    auto sum1 = turn(e, 6) ^ turn(e, 11) ^ turn(e, 25);
    auto choose = (e & f) ^ (~e & g);
    auto first = h + sum1 + choose + kRounds[index] + words[index];
    auto sum0 = turn(a, 2) ^ turn(a, 13) ^ turn(a, 22);
    auto majority = (a & b) ^ (a & c) ^ (b & c);
    auto second = sum0 + majority;

    h = g;
    g = f;
    f = e;
    e = d + first;
    d = c;
    c = b;
    b = a;
    a = first + second;
  }

  state_[0] += a;
  state_[1] += b;
  state_[2] += c;
  state_[3] += d;
  state_[4] += e;
  state_[5] += f;
  state_[6] += g;
  state_[7] += h;
}

void Digest::add(const uint8_t *data, size_t length) {
  length_ += length;

  while (length) {
    // Whole blocks are processed directly from the caller's buffer; only a partial block is
    // buffered.
    if (!holding_ && (length >= sizeof(held_))) {
      block(data);
      data += sizeof(held_);
      length -= sizeof(held_);
      continue;
    }

    auto room = sizeof(held_) - holding_;
    auto taking = length < room ? length : room;
    memcpy(held_ + holding_, data, taking);
    holding_ += taking;
    data += taking;
    length -= taking;

    if (holding_ == sizeof(held_)) {
      block(held_);
      holding_ = 0;
    }
  }
}

void Digest::finish(uint8_t into[kDigestSize]) {
  auto bits = length_ * 8;

  // A one bit, then zeros, then the length; two blocks when the length does not fit in this one.
  held_[holding_++] = 0x80;
  if (holding_ > sizeof(held_) - 8) {
    memset(held_ + holding_, 0, sizeof(held_) - holding_);
    block(held_);
    holding_ = 0;
  }

  memset(held_ + holding_, 0, sizeof(held_) - holding_ - 8);
  for (unsigned index = 0; index < 8; ++index) {
    held_[sizeof(held_) - 1 - index] = static_cast<uint8_t>(bits >> (8 * index));
  }

  block(held_);

  for (unsigned index = 0; index < 8; ++index) {
    into[index * 4] = static_cast<uint8_t>(state_[index] >> 24);
    into[index * 4 + 1] = static_cast<uint8_t>(state_[index] >> 16);
    into[index * 4 + 2] = static_cast<uint8_t>(state_[index] >> 8);
    into[index * 4 + 3] = static_cast<uint8_t>(state_[index]);
  }
}

bool Superblock::sealed() const {
  for (auto byte : digest) {
    if (byte) {
      return true;
    }
  }

  return false;
}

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

  // A shift with a ceiling rather than a product, since the product overflows at the maximum depth
  // and would then compare as if it fit.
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

  into.version = read32(block + kSuperVersion);
  if ((into.version != kVersion) || (read32(block + kSuperBlockSize) != kBlockSize)) {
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

  // The slots must be inside the volume and after the superblock, since a mount reads them by these
  // numbers before it has anything to check them against.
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
  memcpy(into.uuid, block + kSuperUuid, kUuidSize);
  into.identifier = "desktopfs:" + formatUuid(block + kSuperUuid);
  memcpy(into.digest, block + kSuperDigest, kDigestSize);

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
  into.stored = read64(at + kHeaderStored);
  into.root.block = read64(at + kHeaderRootBlock);
  into.root.hash = read64(at + kHeaderRootHash);
  into.root.birth = read64(at + kHeaderRootBirth);

  if ((into.type != kTypeFile) && (into.type != kTypeDirectory) && (into.type != kTypeSymlink)) {
    return false;
  }

  return levelsHold(into.levels, into.blocks());
}

namespace {

// The header of one of the volume's own structures, which may be cleared for one it does not have
// yet, such as the dead list of a volume that has never kept a snapshot.
bool readStructure(const uint8_t *at, ObjectHeader &into) {
  if (readObjectHeader(at, into)) {
    return true;
  }

  return (into.type == kTypeNone) && !into.levels && !into.size && !into.root.block;
}
} // namespace

bool readCheckpoint(const uint8_t *block, Checkpoint &into) {
  into.generation = read64(block + kCheckGeneration);

  // A never-written slot, which is normal: a fresh volume has one checkpoint and three of these.
  if (!into.generation) {
    return false;
  }

  if (checksumExcept(block, kCheckChecksum) != read64(block + kCheckChecksum)) {
    return false;
  }

  into.nextObject = read64(block + kCheckNextObject);
  into.blocksUsed = read64(block + kCheckBlocksUsed);
  into.time = read64(block + kCheckTime);
  into.log = read64(block + kCheckLog);
  into.flags = read64(block + kCheckFlags);

  return readObjectHeader(block + kCheckTable, into.table) &&
         readObjectHeader(block + kCheckMap, into.map) &&
         readStructure(block + kCheckSnapshots, into.snapshots) &&
         readStructure(block + kCheckDead, into.dead);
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
  write64(at + kHeaderStored, from.stored);
  write64(at + kHeaderRootBlock, from.root.block);
  write64(at + kHeaderRootHash, from.root.hash);
  write64(at + kHeaderRootBirth, from.root.birth);
}

void writeCheckpoint(uint8_t *block, const Checkpoint &from) {
  memset(block, 0, kBlockSize);
  write64(block + kCheckGeneration, from.generation);
  write64(block + kCheckNextObject, from.nextObject);
  write64(block + kCheckBlocksUsed, from.blocksUsed);
  write64(block + kCheckTime, from.time);
  write64(block + kCheckLog, from.log);
  write64(block + kCheckFlags, from.flags);
  writeObjectHeader(block + kCheckTable, from.table);
  writeObjectHeader(block + kCheckMap, from.map);
  writeObjectHeader(block + kCheckSnapshots, from.snapshots);
  writeObjectHeader(block + kCheckDead, from.dead);

  // Over the block with the checksum field zeroed, as it already is.
  write64(block + kCheckChecksum, checksum(block, kBlockSize));
}

namespace {

constexpr size_t kLogMagicAt = 0;
constexpr size_t kLogGeneration = 8;
constexpr size_t kLogSequence = 16;
constexpr size_t kLogNext = 24;
constexpr size_t kLogChecksum = 32;
constexpr size_t kLogRecords = 40;
constexpr size_t kLogLength = 44;

constexpr size_t kLogObjectAt = 0;
constexpr size_t kLogSizeAt = 8;
constexpr size_t kLogModifiedAt = 16;
constexpr size_t kLogFlagsAt = 24;
constexpr size_t kLogCountAt = 28;
} // namespace

bool writeLogBlock(uint8_t *block, const LogBlock &from) {
  size_t length = 0;
  for (const auto &record : from.records) {
    length += record.bytes();
  }
  if (kLogHeaderSize + length > kBlockSize) {
    return false;
  }

  memset(block, 0, kBlockSize);
  memcpy(block + kLogMagicAt, kLogMagic, sizeof(kLogMagic));
  write64(block + kLogGeneration, from.generation);
  write64(block + kLogSequence, from.sequence);
  write64(block + kLogNext, from.next);
  write32(block + kLogRecords, static_cast<uint32_t>(from.records.size()));
  write32(block + kLogLength, static_cast<uint32_t>(length));

  auto *at = block + kLogHeaderSize;
  for (const auto &record : from.records) {
    write64(at + kLogObjectAt, record.object);
    write64(at + kLogSizeAt, record.size);
    write64(at + kLogModifiedAt, record.modified);
    write16(at + kLogFlagsAt, record.flags);
    write32(at + kLogCountAt, static_cast<uint32_t>(record.entries.size()));
    at += kLogRecordSize;

    for (const auto &entry : record.entries) {
      write64(at, entry.index);
      write64(at + 8 + kPointerBlock, entry.pointer.block);
      write64(at + 8 + kPointerHash, entry.pointer.hash);
      write64(at + 8 + kPointerBirth, entry.pointer.birth);
      at += kLogEntrySize;
    }
  }

  // Over the block with the checksum field zeroed, as it already is.
  write64(block + kLogChecksum, checksum(block, kBlockSize));
  return true;
}

bool readLogBlock(const uint8_t *block, uint64_t generation, uint64_t sequence, LogBlock &into) {
  if (memcmp(block + kLogMagicAt, kLogMagic, sizeof(kLogMagic)) ||
      (read64(block + kLogGeneration) != generation) ||
      (read64(block + kLogSequence) != sequence) ||
      (checksumExcept(block, kLogChecksum) != read64(block + kLogChecksum))) {
    return false;
  }

  auto count = read32(block + kLogRecords);
  auto length = read32(block + kLogLength);
  if (kLogHeaderSize + length > kBlockSize) {
    return false;
  }

  into.generation = generation;
  into.sequence = sequence;
  into.next = read64(block + kLogNext);
  into.records.clear();

  const auto *at = block + kLogHeaderSize;
  const auto *end = at + length;
  for (uint32_t index = 0; index < count; ++index) {
    if (static_cast<size_t>(end - at) < kLogRecordSize) {
      return false;
    }

    LogRecord record;
    record.object = read64(at + kLogObjectAt);
    record.size = read64(at + kLogSizeAt);
    record.modified = read64(at + kLogModifiedAt);
    record.flags = read16(at + kLogFlagsAt);
    auto entries = read32(at + kLogCountAt);
    at += kLogRecordSize;

    if (static_cast<size_t>(end - at) / kLogEntrySize < entries) {
      return false;
    }

    record.entries.resize(entries);
    for (auto &entry : record.entries) {
      entry.index = read64(at);
      entry.pointer = {read64(at + 8 + kPointerBlock), read64(at + 8 + kPointerHash),
                       read64(at + 8 + kPointerBirth)};
      at += kLogEntrySize;
    }

    into.records.push_back(std::move(record));
  }

  return at == end;
}

void writeSuperblock(uint8_t *block, const Superblock &from) {
  memset(block, 0, kBlockSize);
  memcpy(block + kSuperMagic, kMagic, sizeof(kMagic));
  write32(block + kSuperVersion, kVersion);
  write32(block + kSuperBlockSize, kBlockSize);
  write64(block + kSuperBlockCount, from.blockCount);
  memcpy(block + kSuperUuid, from.uuid, kUuidSize);
  memcpy(block + kSuperLabel, from.label.data(),
         from.label.size() < kLabelSize ? from.label.size() : kLabelSize);
  write32(block + kSuperCheckpointFirst, static_cast<uint32_t>(from.checkpointFirst));
  write32(block + kSuperCheckpointCount, from.checkpointCount);
  memcpy(block + kSuperDigest, from.digest, kDigestSize);
  write64(block + kSuperChecksum, checksum(block, kBlockSize));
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
  return readObjectHeader(at + kSnapshotTable, into.table) &&
         readStructure(at + kSnapshotDead, into.dead);
}

void writeSnapshot(uint8_t *at, const Snapshot &from) {
  memset(at, 0, kSnapshotRecordSize);
  write64(at + kSnapshotGeneration, from.generation);
  write64(at + kSnapshotTime, from.time);
  writeObjectHeader(at + kSnapshotTable, from.table);
  writeObjectHeader(at + kSnapshotDead, from.dead);
  write16(at + kSnapshotNameLength, static_cast<uint16_t>(from.name.size()));
  memcpy(at + kSnapshotName, from.name.data(),
         from.name.size() < kMaximumSnapshotName ? from.name.size() : kMaximumSnapshotName);
}

Pointer readPointer(const uint8_t *block, uint32_t slot) {
  const auto *at = block + static_cast<size_t>(slot) * kPointerSize;
  return {read64(at + kPointerBlock), read64(at + kPointerHash), read64(at + kPointerBirth)};
}

void writePointer(uint8_t *block, uint32_t slot, const Pointer &from) {
  auto *at = block + static_cast<size_t>(slot) * kPointerSize;
  memset(at, 0, kPointerSize);
  write64(at + kPointerBlock, from.block);
  write64(at + kPointerHash, from.hash);
  write64(at + kPointerBirth, from.birth);
}

Freed readFreed(const uint8_t *block, uint32_t slot) {
  const auto *at = block + static_cast<size_t>(slot) * kFreedSize;
  return {read64(at + kFreedBlock), read64(at + kFreedBirth)};
}

void writeFreed(uint8_t *block, uint32_t slot, const Freed &from) {
  auto *at = block + static_cast<size_t>(slot) * kFreedSize;
  write64(at + kFreedBlock, from.block);
  write64(at + kFreedBirth, from.birth);
}

namespace {

// The generation of the one checkpoint an empty volume has, which is every block's birth.
constexpr uint64_t kFirstGeneration = 1;

// The object table of an empty volume: slots for objects 0 and 1, which are never allocated, and
// the root's.
constexpr uint64_t kEmptyTableSize = (kObjectRoot + 1) * kObjectHeaderSize;

// How many volume blocks one block of the free map describes.
constexpr uint64_t kMapSpan = uint64_t{kBlockSize} * 8;

uint64_t blocksFor(uint64_t bytes) { return (bytes + kBlockSize - 1) / kBlockSize; }
} // namespace

bool EmptyVolume::layout(uint64_t blockCount, std::string_view label, const uint8_t uuid[kUuidSize],
                         uint64_t time) {
  // Allocated in the host writer's order: the root directory's block after the slots, then the
  // map's data and its nodes a level at a time from the bottom, then the table.
  auto mapSize = (blockCount + 7) / 8;
  auto mapBlocks = blocksFor(mapSize);
  rootBlock_ = kCheckpointFirst + kCheckpointCount;
  auto cursor = rootBlock_ + 1;

  levels_.assign(1, std::vector<Pointer>(static_cast<size_t>(mapBlocks)));
  firstNode_.assign(1, cursor);
  cursor += mapBlocks;
  for (auto count = mapBlocks; count > 1;) {
    count = (count + kFanout - 1) / kFanout;
    levels_.emplace_back(static_cast<size_t>(count));
    firstNode_.push_back(cursor);
    cursor += count;
  }
  tableBlock_ = cursor++;
  used_ = cursor;

  if ((used_ >= blockCount) || (levels_.size() - 1 > kMaximumLevels)) {
    return false;
  }

  // Every block's contents now depend only on what was placed, so each pointer can be made from
  // the block it names, bottom up. Map blocks past the used ones are all zeros, so most hash alike.
  uint8_t block[kBlockSize];
  memset(block, 0, sizeof(block));
  auto zeros = checksum(block, kBlockSize);
  for (uint64_t index = 0; index < mapBlocks; ++index) {
    auto hash = zeros;
    if (index * kMapSpan < used_) {
      fillMap(index, block);
      hash = checksum(block, kBlockSize);
    }
    levels_[0][static_cast<size_t>(index)] = {firstNode_[0] + index, hash, kFirstGeneration};
  }

  for (size_t level = 1; level < levels_.size(); ++level) {
    for (size_t index = 0; index < levels_[level].size(); ++index) {
      fill(firstNode_[level] + index, block);
      levels_[level][index] = {firstNode_[level] + index, checksum(block, kBlockSize),
                               kFirstGeneration};
    }
  }

  root_ = {};
  root_.type = kTypeDirectory;
  root_.setMode(0755);
  root_.size = kBlockSize;
  root_.modified = time;
  root_.created = time;
  root_.root = {rootBlock_, zeros, kFirstGeneration};

  checkpoint_ = {};
  checkpoint_.generation = kFirstGeneration;
  checkpoint_.nextObject = kObjectRoot + 1;
  checkpoint_.blocksUsed = used_;
  checkpoint_.time = time;

  checkpoint_.map.type = kTypeFile;
  checkpoint_.map.levels = static_cast<uint32_t>(levels_.size() - 1);
  checkpoint_.map.size = mapSize;
  checkpoint_.map.modified = time;
  checkpoint_.map.created = time;
  checkpoint_.map.root = levels_.back().front();

  fillTable(block);
  checkpoint_.table.type = kTypeFile;
  checkpoint_.table.size = kEmptyTableSize;
  checkpoint_.table.modified = time;
  checkpoint_.table.created = time;
  checkpoint_.table.root = {tableBlock_, checksum(block, kBlockSize), kFirstGeneration};

  superblock_ = {};
  superblock_.version = kVersion;
  superblock_.blockCount = blockCount;
  superblock_.checkpointFirst = kCheckpointFirst;
  superblock_.checkpointCount = kCheckpointCount;
  superblock_.label = std::string(label.substr(0, kLabelSize));
  memcpy(superblock_.uuid, uuid, kUuidSize);
  return true;
}

void EmptyVolume::fill(uint64_t block, uint8_t into[kBlockSize]) const {
  memset(into, 0, kBlockSize);
  if (block == kSuperblockBlock) {
    writeSuperblock(into, superblock_);
    return;
  }

  if (block == kCheckpointFirst + (kFirstGeneration % kCheckpointCount)) {
    writeCheckpoint(into, checkpoint_);
    return;
  }

  if (block == tableBlock_) {
    fillTable(into);
    return;
  }

  // The map's data, or a node of its tree naming up to kFanout blocks of the level below.
  for (size_t level = 0; level < levels_.size(); ++level) {
    auto first = firstNode_[level];
    if ((block < first) || (block >= first + levels_[level].size())) {
      continue;
    }

    auto index = block - first;
    if (!level) {
      fillMap(index, into);
      return;
    }

    const auto &below = levels_[level - 1];
    for (uint32_t slot = 0; slot < kFanout; ++slot) {
      auto at = index * kFanout + slot;
      if (at >= below.size()) {
        break;
      }
      writePointer(into, slot, below[static_cast<size_t>(at)]);
    }
    return;
  }

  // The other checkpoint slots, and the root directory's block, which holds no records.
}

void EmptyVolume::fillMap(uint64_t index, uint8_t into[kBlockSize]) const {
  memset(into, 0, kBlockSize);
  auto first = index * kMapSpan;
  if (first >= used_) {
    return;
  }

  // Every block below used() is in use, and no other.
  auto count = used_ - first < kMapSpan ? used_ - first : kMapSpan;
  memset(into, 0xff, static_cast<size_t>(count / 8));
  if (count % 8) {
    into[count / 8] = static_cast<uint8_t>((1u << (count % 8)) - 1);
  }
}

void EmptyVolume::fillTable(uint8_t into[kBlockSize]) const {
  memset(into, 0, kBlockSize);
  writeObjectHeader(into + kObjectRoot * kObjectHeaderSize, root_);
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

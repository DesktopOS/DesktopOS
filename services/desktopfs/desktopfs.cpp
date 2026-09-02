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
constexpr size_t kSuperChecksum = kSuperChecksumOffset;
constexpr size_t kSuperDigest = kSuperDigestOffset;
constexpr size_t kSuperSize = kSuperDigest + kDigestSize;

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
constexpr size_t kHeaderStored = 48;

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

namespace {

// The round constants SHA-256 is defined with: the first thirty-two bits of the fractional parts of
// the cube roots of the first sixty-four primes.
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
    // Big-endian, unlike everything else here: it is what the specification says and what every
    // other implementation of it agrees on.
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
    // Whole blocks straight out of the caller's buffer, and only a partial one is ever held.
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

  // A one bit, then zeroes, then the length. Two blocks when the length will not fit in this one.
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

bool expand(const uint8_t *from, size_t fromLength, uint8_t *into, size_t length) {
  size_t at = 0;
  size_t out = 0;

  // The extension bytes a nibble of fifteen introduces, each adding itself and 255 meaning "and
  // more". Written once because the two nibbles use it identically.
  auto more = [&](size_t &value) {
    while (at < fromLength) {
      auto byte = from[at++];
      value += byte;
      if (byte != 255) {
        return true;
      }
    }

    return false;
  };

  while (at < fromLength) {
    auto token = from[at++];

    size_t literals = token >> 4;
    if ((literals == 15) && !more(literals)) {
      return false;
    }

    if ((literals > fromLength - at) || (literals > length - out)) {
      return false;
    }

    memcpy(into + out, from + at, literals);
    at += literals;
    out += literals;

    // A sequence with no match is how a block ends.
    if (at == fromLength) {
      break;
    }

    if (fromLength - at < 2) {
      return false;
    }

    size_t offset = static_cast<size_t>(from[at]) | (static_cast<size_t>(from[at + 1]) << 8);
    at += 2;

    if (!offset || (offset > out)) {
      return false;
    }

    size_t match = static_cast<size_t>(token & 15) + 4;
    if (((token & 15) == 15) && !more(match)) {
      return false;
    }

    if (match > length - out) {
      return false;
    }

    auto start = out - offset;
    if (offset >= match) {
      // The ordinary case, where what is being copied and what it is being copied into do not
      // touch.
      memcpy(into + out, into + start, match);
    } else {
      // A byte at a time, because the match overlaps its own destination -- which is how a run of
      // one repeated byte is expressed, and is the reason this cannot always be a memcpy.
      for (size_t index = 0; index < match; ++index) {
        into[out + index] = into[start + index];
      }
    }

    out += match;
  }

  return out == length;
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
  into.root.block = read64(at + kHeaderRootBlock);
  into.root.hash = read64(at + kHeaderRootHash);
  into.stored = read64(at + kHeaderStored);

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
  write64(at + kHeaderStored, from.stored);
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

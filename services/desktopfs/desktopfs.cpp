/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#include "desktopfs.h"

#include <algorithm>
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

// XXH3's default secret, from the reference implementation.
constexpr uint8_t kSecret[192] = {
    0xb8, 0xfe, 0x6c, 0x39, 0x23, 0xa4, 0x4b, 0xbe, 0x7c, 0x01, 0x81, 0x2c, 0xf7, 0x21, 0xad, 0x1c,
    0xde, 0xd4, 0x6d, 0xe9, 0x83, 0x90, 0x97, 0xdb, 0x72, 0x40, 0xa4, 0xa4, 0xb7, 0xb3, 0x67, 0x1f,
    0xcb, 0x79, 0xe6, 0x4e, 0xcc, 0xc0, 0xe5, 0x78, 0x82, 0x5a, 0xd0, 0x7d, 0xcc, 0xff, 0x72, 0x21,
    0xb8, 0x08, 0x46, 0x74, 0xf7, 0x43, 0x24, 0x8e, 0xe0, 0x35, 0x90, 0xe6, 0x81, 0x3a, 0x26, 0x4c,
    0x3c, 0x28, 0x52, 0xbb, 0x91, 0xc3, 0x00, 0xcb, 0x88, 0xd0, 0x65, 0x8b, 0x1b, 0x53, 0x2e, 0xa3,
    0x71, 0x64, 0x48, 0x97, 0xa2, 0x0d, 0xf9, 0x4e, 0x38, 0x19, 0xef, 0x46, 0xa9, 0xde, 0xac, 0xd8,
    0xa8, 0xfa, 0x76, 0x3f, 0xe3, 0x9c, 0x34, 0x3f, 0xf9, 0xdc, 0xbb, 0xc7, 0xc7, 0x0b, 0x4f, 0x1d,
    0x8a, 0x51, 0xe0, 0x4b, 0xcd, 0xb4, 0x59, 0x31, 0xc8, 0x9f, 0x7e, 0xc9, 0xd9, 0x78, 0x73, 0x64,
    0xea, 0xc5, 0xac, 0x83, 0x34, 0xd3, 0xeb, 0xc3, 0xc5, 0x81, 0xa0, 0xff, 0xfa, 0x13, 0x63, 0xeb,
    0x17, 0x0d, 0xdd, 0x51, 0xb7, 0xf0, 0xda, 0x49, 0xd3, 0x16, 0x55, 0x26, 0x29, 0xd4, 0x68, 0x9e,
    0x2b, 0x16, 0xbe, 0x58, 0x7d, 0x47, 0xa1, 0xfc, 0x8f, 0xf8, 0xb8, 0xd1, 0x7a, 0xd0, 0x31, 0xce,
    0x45, 0xcb, 0x3a, 0x8f, 0x95, 0x16, 0x04, 0x28, 0xaf, 0xd7, 0xfb, 0xca, 0xbb, 0x4b, 0x40, 0x7e,
};

constexpr uint64_t kPrime32One = 0x9e3779b1u;
constexpr uint64_t kPrime32Two = 0x85ebca77u;
constexpr uint64_t kPrime32Three = 0xc2b2ae3du;
constexpr uint64_t kPrime64One = 0x9e3779b185ebca87ull;
constexpr uint64_t kPrime64Two = 0xc2b2ae3d27d4eb4full;
constexpr uint64_t kPrime64Three = 0x165667b19e3779f9ull;
constexpr uint64_t kPrime64Four = 0x85ebca77c2b2ae63ull;
constexpr uint64_t kPrime64Five = 0x27d4eb2f165667c5ull;

constexpr size_t kStripe = 64;

// How many stripes go between scrambles: a round of 1 KB.
constexpr size_t kStripesPerRound = (sizeof(kSecret) - kStripe) / 8;

// One 64-byte stripe into the eight accumulators, keyed by the secret at `key`.
void accumulate(uint64_t accumulators[8], const uint8_t *stripe, const uint8_t *key) {
  for (unsigned lane = 0; lane < 8; ++lane) {
    auto value = read64(stripe + 8 * lane);
    auto keyed = value ^ read64(key + 8 * lane);
    accumulators[lane ^ 1] += value;
    accumulators[lane] += (keyed & 0xffffffffu) * (keyed >> 32);
  }
}

uint64_t foldedProduct(uint64_t one, uint64_t other) {
  auto product = static_cast<unsigned __int128>(one) * other;
  return static_cast<uint64_t>(product) ^ static_cast<uint64_t>(product >> 64);
}

uint64_t avalanche(uint64_t value) {
  value ^= value >> 37;
  value *= 0x165667919e3779f9ull;
  return value ^ (value >> 32);
}

uint64_t mergeAccumulators(const uint64_t accumulators[8], const uint8_t *key, uint64_t start) {
  auto result = start;
  for (unsigned pair = 0; pair < 4; ++pair) {
    result += foldedProduct(accumulators[2 * pair] ^ read64(key + 16 * pair),
                            accumulators[2 * pair + 1] ^ read64(key + 16 * pair + 8));
  }
  return avalanche(result);
}

// Field offsets, written out rather than as a packed struct so the layout is one list that can be
// compared with tools/desktopfs.py rather than something the compiler decides.
constexpr size_t kSuperMagic = 0;
constexpr size_t kSuperVersion = 8;
constexpr size_t kSuperBlockSize = 12;
constexpr size_t kSuperBlockCount = 16;
constexpr size_t kSuperUuid = 24;
constexpr size_t kSuperLabel = 40;
constexpr size_t kSuperChecks = 104;
constexpr size_t kSuperFlags = 106;
constexpr size_t kSuperMirror = 112;
constexpr size_t kSuperCheck = kSuperCheckOffset;
constexpr size_t kSuperDigest = kSuperDigestOffset;
constexpr size_t kSuperSize = kSuperDigest + kDigestSize;

// The first 32 bytes are in the clear on an encrypted volume, so a mount can choose the newest
// checkpoint before it decrypts the rest.
constexpr size_t kCheckGeneration = 0;
constexpr size_t kCheckKey = 8;
constexpr size_t kCheckCheck = 16;
constexpr size_t kCheckTime = 32;
constexpr size_t kCheckFeatures = 40;
constexpr size_t kCheckNextObject = 48;
constexpr size_t kCheckBlocksUsed = 56;
constexpr size_t kCheckLog = 64;
constexpr size_t kCheckFlags = 72;
constexpr size_t kCheckScrubbed = 80;
constexpr size_t kCheckConvertFrom = 88;
constexpr size_t kCheckConvertTo = 90;
constexpr size_t kCheckConvertObject = 96;
constexpr size_t kCheckConvertIndex = 104;
constexpr size_t kCheckHeld = 112;
constexpr size_t kCheckRevert = 120;
constexpr size_t kCheckTable = 128;
constexpr size_t kCheckObjects = 256;
constexpr size_t kCheckMap = 384;
constexpr size_t kCheckSnapshots = 512;
constexpr size_t kCheckDead = 640;
constexpr size_t kCheckShared = 768;
constexpr size_t kCheckKept = 896;
constexpr size_t kCheckReplicaOf = 1024;
constexpr size_t kCheckReceivingFrom = 1040;
constexpr size_t kCheckReceivingTo = 1056;
static_assert(kCheckKept + kObjectHeaderSize <= kBlockSize);

constexpr size_t kHeaderType = 0;
constexpr size_t kHeaderLevels = 1;
constexpr size_t kHeaderFlags = 2;
constexpr size_t kHeaderMode = 4;
constexpr size_t kHeaderSize = 8;
constexpr size_t kHeaderModified = 16;
constexpr size_t kHeaderCreated = 24;
constexpr size_t kHeaderBorn = 32;
constexpr size_t kHeaderParent = 40;
constexpr size_t kHeaderContents = 48;
constexpr size_t kHeaderChanged = 56;
constexpr size_t kHeaderGrafted = 64;
constexpr size_t kHeaderRoot = 72;
constexpr size_t kHeaderOccupied = 104;
static_assert(kHeaderRoot + kPointerSize <= kHeaderOccupied);
static_assert(kHeaderOccupied + 8 <= kObjectHeaderSize);

// A pointer: the block with the flags in its top sixteen bits, the birth with the key generation in
// its top sixteen, then the check, low half first.
constexpr size_t kPointerBlock = 0;
constexpr size_t kPointerBirth = 8;
constexpr size_t kPointerCheck = 16;

constexpr size_t kFreedBlock = 0;
constexpr size_t kFreedBirth = 8;

constexpr size_t kSnapshotGeneration = 0;
constexpr size_t kSnapshotTime = 8;
constexpr size_t kSnapshotHeld = 16;
constexpr size_t kSnapshotKind = 24;
constexpr size_t kSnapshotNameLength = 26;
constexpr size_t kSnapshotUuid = 32;
constexpr size_t kSnapshotSource = 48;
constexpr size_t kSnapshotTable = 64;
constexpr size_t kSnapshotDead = 192;
constexpr size_t kSnapshotName = 320;
static_assert(kSnapshotName + kMaximumSnapshotName <= kSnapshotRecordSize);

constexpr size_t kRecordObject = 0;
constexpr size_t kRecordLength = 8;
constexpr size_t kRecordNameLength = 12;
constexpr size_t kRecordType = 14;
constexpr size_t kRecordFlags = 15;

constexpr size_t kLogMagicAt = 0;
constexpr size_t kLogGeneration = 8;
constexpr size_t kLogSequence = 16;
constexpr size_t kLogNext = 24;
constexpr size_t kLogCheck = 32;
constexpr size_t kLogRecords = 48;
constexpr size_t kLogLength = 52;
static_assert(kLogLength + 4 == kLogHeaderSize);

constexpr size_t kLogObjectAt = 0;
constexpr size_t kLogSizeAt = 8;
constexpr size_t kLogModifiedAt = 16;
constexpr size_t kLogKindAt = 24;
constexpr size_t kLogFlagsAt = 26;
constexpr size_t kLogModeAt = 28;
constexpr size_t kLogCountAt = 32;

Check readCheck(const uint8_t *at) { return {read64(at), read64(at + 8)}; }

void writeCheck(uint8_t *at, const Check &from) {
  write64(at, from.low);
  write64(at + 8, from.high);
}

Pointer pointerAt(const uint8_t *at) {
  auto block = read64(at + kPointerBlock);
  auto birth = read64(at + kPointerBirth);
  return {block & kPointerFieldMask, readCheck(at + kPointerCheck), birth & kPointerFieldMask,
          static_cast<uint16_t>(block >> 48), static_cast<uint16_t>(birth >> 48)};
}

void putPointer(uint8_t *at, const Pointer &from) {
  write64(at + kPointerBlock,
          (from.block & kPointerFieldMask) | (static_cast<uint64_t>(from.flags) << 48));
  write64(at + kPointerBirth,
          (from.birth & kPointerFieldMask) | (static_cast<uint64_t>(from.key) << 48));
  writeCheck(at + kPointerCheck, from.check);
}

// The check of a block with its own 16-byte check field treated as zero, for the structures that
// carry one.
Check checkExcept(const uint8_t *block, size_t at) {
  uint8_t copy[kBlockSize];
  memcpy(copy, block, kBlockSize);
  memset(copy + at, 0, 16);
  return check(copy);
}
} // namespace

// Formatted here rather than with printf so this file only deals in bytes.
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

Check check(const uint8_t block[kBlockSize]) {
  // XXH3's path for inputs longer than 240 bytes, which every block is: rounds of 16 stripes, each
  // round scrambled, then the stripes left and the block's last 64 bytes, then the accumulators
  // merged twice for the two halves.
  constexpr size_t kLength = kBlockSize;
  uint64_t accumulators[8] = {kPrime32Three, kPrime64One, kPrime64Two,  kPrime64Three,
                              kPrime64Four,  kPrime32Two, kPrime64Five, kPrime32One};

  constexpr size_t kRound = kStripe * kStripesPerRound;
  constexpr size_t kRounds = (kLength - 1) / kRound;
  for (size_t round = 0; round < kRounds; ++round) {
    for (size_t stripe = 0; stripe < kStripesPerRound; ++stripe) {
      accumulate(accumulators, block + round * kRound + stripe * kStripe, kSecret + stripe * 8);
    }

    const auto *key = kSecret + sizeof(kSecret) - kStripe;
    for (unsigned lane = 0; lane < 8; ++lane) {
      auto value = accumulators[lane];
      value ^= value >> 47;
      value ^= read64(key + 8 * lane);
      accumulators[lane] = value * kPrime32One;
    }
  }

  constexpr size_t kLeft = ((kLength - 1) - kRound * kRounds) / kStripe;
  for (size_t stripe = 0; stripe < kLeft; ++stripe) {
    accumulate(accumulators, block + kRounds * kRound + stripe * kStripe, kSecret + stripe * 8);
  }
  accumulate(accumulators, block + kLength - kStripe, kSecret + sizeof(kSecret) - kStripe - 7);

  Check result;
  result.low = mergeAccumulators(accumulators, kSecret + 11, kLength * kPrime64One);
  result.high = mergeAccumulators(accumulators, kSecret + sizeof(kSecret) - kStripe - 11,
                                  ~(kLength * kPrime64Two));
  return result;
}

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

Check sealCheck(const uint8_t block[kBlockSize]) {
  Digest digest;
  digest.add(block, kBlockSize);
  uint8_t result[kDigestSize];
  digest.finish(result);
  return {read64(result), read64(result + 8)};
}

bool Superblock::sealed() const {
  for (auto byte : digest) {
    if (byte) {
      return true;
    }
  }

  return false;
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

  if (!(checkExcept(block, kSuperCheck) == readCheck(block + kSuperCheck))) {
    return false;
  }

  into.blockCount = read64(block + kSuperBlockCount);
  into.checks = read16(block + kSuperChecks);
  into.flags = read16(block + kSuperFlags);
  into.mirror = read64(block + kSuperMirror);

  if (into.flags & ~kKnownVolumeFlags) {
    return false;
  }

  // Both root areas, and something between them.
  if (into.blockCount <= 2 * kRootAreaBlocks) {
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

  // A sealed volume's tree is a hash tree, and only a sealed volume's.
  if (into.checks != (into.sealed() ? kChecksSha256 : kChecksXxh3)) {
    return false;
  }

  // A mirror distance a writer makes: a power of two inside the volume, and none on a sealed one.
  if (into.mirror &&
      (into.sealed() || (into.mirror & (into.mirror - 1)) || (into.mirror >= into.blockCount))) {
    return false;
  }

  static_assert(kSuperSize <= kBlockSize);
  return true;
}

bool readObjectHeader(const uint8_t *at, ObjectHeader &into) {
  into.type = at[kHeaderType];
  into.levels = at[kHeaderLevels];
  into.flags = read16(at + kHeaderFlags);
  into.permissions = read16(at + kHeaderMode) & kModeMask;
  into.size = read64(at + kHeaderSize);
  into.modified = read64(at + kHeaderModified);
  into.created = read64(at + kHeaderCreated);
  into.born = read64(at + kHeaderBorn);
  into.parent = read64(at + kHeaderParent);
  into.contents = read64(at + kHeaderContents);
  into.changed = read64(at + kHeaderChanged);
  into.grafted = read64(at + kHeaderGrafted);
  into.root = pointerAt(at + kHeaderRoot);
  auto occupied = read64(at + kHeaderOccupied);
  into.counted = occupied != 0;
  into.occupied = occupied ? occupied - 1 : 0;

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

  if (!(checkExcept(block, kCheckCheck) == readCheck(block + kCheckCheck))) {
    return false;
  }

  into.key = read16(block + kCheckKey);
  return into.key || readCheckpointBody(block, into);
}

bool readCheckpointBody(const uint8_t *block, Checkpoint &into) {
  into.time = read64(block + kCheckTime);
  into.features = read64(block + kCheckFeatures);
  into.nextObject = read64(block + kCheckNextObject);
  into.blocksUsed = read64(block + kCheckBlocksUsed);
  into.log = read64(block + kCheckLog);
  into.flags = read64(block + kCheckFlags);
  into.scrubbed = read64(block + kCheckScrubbed);
  into.convertFrom = read16(block + kCheckConvertFrom);
  into.convertTo = read16(block + kCheckConvertTo);
  into.convertObject = read64(block + kCheckConvertObject);
  into.convertIndex = read64(block + kCheckConvertIndex);
  into.held = read64(block + kCheckHeld);
  into.revert = read64(block + kCheckRevert);
  memcpy(into.replicaOf, block + kCheckReplicaOf, kUuidSize);
  memcpy(into.receivingFrom, block + kCheckReceivingFrom, kUuidSize);
  memcpy(into.receivingTo, block + kCheckReceivingTo, kUuidSize);

  // A revert recorded without the feature, or the feature with none, is no checkpoint any writer
  // made either.
  if (((into.features & kFeatureReverting) != 0) != (into.revert != 0)) {
    return false;
  }

  // A conversion between one generation and itself, or recorded without the feature, is no
  // checkpoint any writer made, as a wrong key's body is not.
  auto converting = (into.features & kFeatureConverting) != 0;
  if (converting
          ? (into.convertFrom == into.convertTo)
          : (into.convertFrom || into.convertTo || into.convertObject || into.convertIndex)) {
    return false;
  }

  // A replica names what it copies, and only a replica receives, into a snapshot it names.
  auto zero = [](const uint8_t *uuid) {
    return std::all_of(uuid, uuid + kUuidSize, [](uint8_t byte) { return !byte; });
  };
  auto replica = (into.features & kFeatureReplica) != 0;
  auto receiving = (into.flags & kCheckpointReceiving) != 0;
  if ((replica == zero(into.replicaOf)) || (receiving && !replica) ||
      (receiving == zero(into.receivingTo)) || (!receiving && !zero(into.receivingFrom))) {
    return false;
  }

  return readObjectHeader(block + kCheckTable, into.table) &&
         readObjectHeader(block + kCheckObjects, into.objects) &&
         readObjectHeader(block + kCheckMap, into.map) &&
         readStructure(block + kCheckSnapshots, into.snapshots) &&
         readStructure(block + kCheckDead, into.dead) &&
         readStructure(block + kCheckShared, into.shared) &&
         readStructure(block + kCheckKept, into.kept);
}

void writeObjectHeader(uint8_t *at, const ObjectHeader &from) {
  memset(at, 0, kObjectHeaderSize);
  at[kHeaderType] = static_cast<uint8_t>(from.type);
  at[kHeaderLevels] = static_cast<uint8_t>(from.levels);
  write16(at + kHeaderFlags, from.flags);
  write16(at + kHeaderMode, from.permissions & kModeMask);
  write64(at + kHeaderSize, from.size);
  write64(at + kHeaderModified, from.modified);
  write64(at + kHeaderCreated, from.created);
  write64(at + kHeaderBorn, from.born);
  write64(at + kHeaderParent, from.parent);
  write64(at + kHeaderContents, from.contents);
  write64(at + kHeaderChanged, from.changed);
  write64(at + kHeaderGrafted, from.grafted);
  putPointer(at + kHeaderRoot, from.root);
  write64(at + kHeaderOccupied, from.counted ? from.occupied + 1 : 0);
}

void writeCheckpoint(uint8_t *block, const Checkpoint &from) {
  memset(block, 0, kBlockSize);
  write64(block + kCheckGeneration, from.generation);
  write16(block + kCheckKey, from.key);
  write64(block + kCheckTime, from.time);
  write64(block + kCheckFeatures, from.features);
  write64(block + kCheckNextObject, from.nextObject);
  write64(block + kCheckBlocksUsed, from.blocksUsed);
  write64(block + kCheckLog, from.log);
  write64(block + kCheckFlags, from.flags);
  write64(block + kCheckScrubbed, from.scrubbed);
  write16(block + kCheckConvertFrom, from.convertFrom);
  write16(block + kCheckConvertTo, from.convertTo);
  write64(block + kCheckConvertObject, from.convertObject);
  write64(block + kCheckConvertIndex, from.convertIndex);
  write64(block + kCheckHeld, from.held);
  write64(block + kCheckRevert, from.revert);
  writeObjectHeader(block + kCheckTable, from.table);
  writeObjectHeader(block + kCheckObjects, from.objects);
  writeObjectHeader(block + kCheckMap, from.map);
  writeObjectHeader(block + kCheckSnapshots, from.snapshots);
  writeObjectHeader(block + kCheckDead, from.dead);
  writeObjectHeader(block + kCheckShared, from.shared);
  writeObjectHeader(block + kCheckKept, from.kept);
  memcpy(block + kCheckReplicaOf, from.replicaOf, kUuidSize);
  memcpy(block + kCheckReceivingFrom, from.receivingFrom, kUuidSize);
  memcpy(block + kCheckReceivingTo, from.receivingTo, kUuidSize);

  // Over the block with the check field zeroed, as it already is.
  writeCheck(block + kCheckCheck, check(block));
}

// XTS encrypts each 16 bytes of a block apart from the others, under a tweak of its place, so
// putting back the clear part leaves the rest decryptable.
void encryptCheckpoint(uint8_t *block, uint64_t number, const Cipher &cipher) {
  uint8_t clear[kCheckpointClear];
  memcpy(clear, block, sizeof(clear));
  cipher.encrypt(number, block);
  memcpy(block, clear, sizeof(clear));
  memset(block + kCheckCheck, 0, 16);
  writeCheck(block + kCheckCheck, check(block));
}

void decryptCheckpoint(uint8_t *block, uint64_t number, const Cipher &cipher) {
  uint8_t clear[kCheckpointClear];
  memcpy(clear, block, sizeof(clear));
  cipher.decrypt(number, block);
  memcpy(block, clear, sizeof(clear));
}

namespace {

constexpr size_t kKeyGeneration = 8;
constexpr size_t kKeyLength = 16;
constexpr size_t kKeyDigest = 32;
} // namespace

bool readKeyArea(const uint8_t *area, uint64_t &generation, std::vector<uint8_t> &payload) {
  if (memcmp(area, kKeyAreaMagic, sizeof(kKeyAreaMagic))) {
    return false;
  }

  auto length = read32(area + kKeyLength);
  if (length > kKeyAreaPayload) {
    return false;
  }

  Digest digest;
  digest.add(area + kKeyAreaHeader, length);
  uint8_t found[kDigestSize];
  digest.finish(found);
  if (memcmp(found, area + kKeyDigest, kDigestSize)) {
    return false;
  }

  generation = read64(area + kKeyGeneration);
  payload.assign(area + kKeyAreaHeader, area + kKeyAreaHeader + length);
  return true;
}

bool writeKeyArea(uint8_t *area, uint64_t generation, const std::vector<uint8_t> &payload) {
  if (payload.size() > kKeyAreaPayload) {
    return false;
  }

  memset(area, 0, kKeyAreaBlocks * kBlockSize);
  memcpy(area, kKeyAreaMagic, sizeof(kKeyAreaMagic));
  write64(area + kKeyGeneration, generation);
  write32(area + kKeyLength, static_cast<uint32_t>(payload.size()));
  memcpy(area + kKeyAreaHeader, payload.data(), payload.size());
  Digest digest;
  digest.add(payload.data(), payload.size());
  digest.finish(area + kKeyDigest);
  return true;
}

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
    // A record changing names keeps its directories, or the file it exchanges with, where a file's
    // data record keeps its length and time, and counts the bytes of its names where that counts
    // pointers.
    auto data = record.kind == kLogData;
    auto naming = !data && (record.kind != kLogExchange);
    write64(at + kLogObjectAt, record.object);
    write64(at + kLogSizeAt,
            data ? record.size : ((record.kind == kLogExchange) ? record.other : record.directory));
    write64(at + kLogModifiedAt,
            data ? record.modified : ((record.kind == kLogRename) ? record.into : record.modified));
    write16(at + kLogKindAt, record.kind);
    write16(at + kLogFlagsAt, record.flags);
    write16(at + kLogModeAt, record.mode);
    write32(at + kLogCountAt, static_cast<uint32_t>(data     ? record.entries.size()
                                                    : naming ? record.named()
                                                             : 0));
    at += kLogRecordSize;

    if (naming) {
      memset(at, 0, record.named());
      write16(at, static_cast<uint16_t>(record.name.size()));
      write16(at + 2, static_cast<uint16_t>(record.to.size()));
      memcpy(at + 4, record.name.data(), record.name.size());
      memcpy(at + 4 + record.name.size(), record.to.data(), record.to.size());
      at += record.named();
    }

    for (const auto &entry : record.entries) {
      write64(at, entry.index);
      putPointer(at + 8, entry.pointer);
      at += kLogEntrySize;
    }
  }

  // Over the block with the check field zeroed, as it already is.
  writeCheck(block + kLogCheck, check(block));
  return true;
}

bool readLogBlock(const uint8_t *block, uint64_t generation, uint64_t sequence, LogBlock &into) {
  if (memcmp(block + kLogMagicAt, kLogMagic, sizeof(kLogMagic)) ||
      (read64(block + kLogGeneration) != generation) ||
      (read64(block + kLogSequence) != sequence) ||
      !(checkExcept(block, kLogCheck) == readCheck(block + kLogCheck))) {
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
    record.kind = read16(at + kLogKindAt);
    record.flags = read16(at + kLogFlagsAt);
    record.mode = read16(at + kLogModeAt) & kModeMask;
    auto entries = read32(at + kLogCountAt);
    at += kLogRecordSize;

    // A kind this does not know ends the log, as a record it cannot apply does.
    if ((record.kind < kLogData) || (record.kind > kLogExchange)) {
      return false;
    }
    if (record.kind == kLogExchange) {
      record.other = record.size;
      into.records.push_back(std::move(record));
      continue;
    }
    if (record.kind != kLogData) {
      if ((entries < 4) || (entries % 8) || (static_cast<size_t>(end - at) < entries)) {
        return false;
      }
      size_t nameLength = read16(at);
      size_t toLength = read16(at + 2);
      if ((4 + nameLength + toLength > entries) || (nameLength > kMaximumNameLength) ||
          (toLength > kMaximumNameLength)) {
        return false;
      }
      record.directory = record.size;
      record.into = record.modified;
      record.name.assign(reinterpret_cast<const char *>(at + 4), nameLength);
      record.to.assign(reinterpret_cast<const char *>(at + 4 + nameLength), toLength);
      at += entries;
      into.records.push_back(std::move(record));
      continue;
    }

    if (static_cast<size_t>(end - at) / kLogEntrySize < entries) {
      return false;
    }

    record.entries.resize(entries);
    for (auto &entry : record.entries) {
      entry.index = read64(at);
      entry.pointer = pointerAt(at + 8);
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
  write16(block + kSuperChecks, from.checks);
  write16(block + kSuperFlags, from.flags);
  write64(block + kSuperMirror, from.mirror);
  memcpy(block + kSuperDigest, from.digest, kDigestSize);
  writeCheck(block + kSuperCheck, check(block));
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
  into.held = read64(at + kSnapshotHeld);
  into.kind = read16(at + kSnapshotKind);
  memcpy(into.uuid, at + kSnapshotUuid, kUuidSize);
  memcpy(into.source, at + kSnapshotSource, kUuidSize);
  into.name.assign(reinterpret_cast<const char *>(at + kSnapshotName), length);
  return readObjectHeader(at + kSnapshotTable, into.table) &&
         readStructure(at + kSnapshotDead, into.dead);
}

void writeSnapshot(uint8_t *at, const Snapshot &from) {
  memset(at, 0, kSnapshotRecordSize);
  write64(at + kSnapshotGeneration, from.generation);
  write64(at + kSnapshotTime, from.time);
  write64(at + kSnapshotHeld, from.held);
  write16(at + kSnapshotKind, from.kind);
  memcpy(at + kSnapshotUuid, from.uuid, kUuidSize);
  memcpy(at + kSnapshotSource, from.source, kUuidSize);
  writeObjectHeader(at + kSnapshotTable, from.table);
  writeObjectHeader(at + kSnapshotDead, from.dead);
  auto length = from.name.size() < kMaximumSnapshotName ? from.name.size() : kMaximumSnapshotName;
  write16(at + kSnapshotNameLength, static_cast<uint16_t>(length));
  memcpy(at + kSnapshotName, from.name.data(), length);
}

Pointer readPointer(const uint8_t *block, uint32_t slot) {
  return pointerAt(block + static_cast<size_t>(slot) * kPointerSize);
}

void writePointer(uint8_t *block, uint32_t slot, const Pointer &from) {
  putPointer(block + static_cast<size_t>(slot) * kPointerSize, from);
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

Shared readShared(const uint8_t *block, uint32_t slot) {
  const auto *at = block + static_cast<size_t>(slot) * kSharedSize;
  return {read64(at), read32(at + 8), read32(at + 12)};
}

void writeShared(uint8_t *block, uint32_t slot, const Shared &from) {
  auto *at = block + static_cast<size_t>(slot) * kSharedSize;
  write64(at, from.block);
  write32(at + 8, from.length);
  write32(at + 12, from.extra);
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

// What an empty volume of that many blocks uses below the root area's copy at its end: the root
// area, the root directory's block, the free map and its nodes, the object map and the table.
uint64_t emptyUsed(uint64_t blockCount) {
  auto mapBlocks = blocksFor((blockCount + 7) / 8);
  auto used = kRootAreaBlocks + 1 + mapBlocks;
  for (auto count = mapBlocks; count > 1;) {
    count = (count + kFanout - 1) / kFanout;
    used += count;
  }
  return used + 2;
}
} // namespace

uint64_t mirrorDistance(uint64_t blockCount) {
  constexpr uint64_t kMost = (uint64_t{512} << 20) / kBlockSize;
  uint64_t distance = 1;
  while ((distance * 2 <= blockCount / 4) && (distance * 2 <= kMost)) {
    distance *= 2;
  }

  // Every block an empty volume uses past its root area has its copy past what it uses, at a
  // distance of whole stretches it lies inside, and before the root area at the end.
  auto used = emptyUsed(blockCount);
  if ((blockCount <= 2 * kRootAreaBlocks) || (distance < used) ||
      (distance + used > blockCount - kRootAreaBlocks)) {
    return 0;
  }
  return distance;
}

bool EmptyVolume::layout(uint64_t blockCount, std::string_view label, const uint8_t uuid[kUuidSize],
                         uint64_t time, const Cipher *cipher, const std::vector<uint8_t> &keys,
                         uint16_t volumeFlags) {
  cipher_ = cipher;
  key_ = cipher ? kFirstKey : 0;
  keyArea_.clear();
  if (cipher) {
    keyArea_.resize(kKeyAreaBlocks * kBlockSize);
    if (!writeKeyArea(keyArea_.data(), 1, keys)) {
      return false;
    }
  }

  // Allocated in the host writer's order: the root directory's block after the root area, then the
  // map's data and its nodes a level at a time from the bottom, then the object map and the table.
  auto mapSize = (blockCount + 7) / 8;
  auto mapBlocks = blocksFor(mapSize);
  rootBlock_ = kRootAreaBlocks;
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
  objectsBlock_ = cursor++;
  tableBlock_ = cursor++;
  used_ = cursor;

  if ((blockCount < kRootAreaBlocks) || (used_ >= blockCount - kRootAreaBlocks) ||
      (levels_.size() - 1 > kMaximumLevels)) {
    return false;
  }

  superblock_ = {};
  superblock_.version = kVersion;
  superblock_.blockCount = blockCount;
  superblock_.label = std::string(label.substr(0, kLabelSize));
  superblock_.mirror = mirrorDistance(blockCount);
  superblock_.flags = volumeFlags;
  memcpy(superblock_.uuid, uuid, kUuidSize);

  // Every block it uses past the root area is mirrored, if any is.
  uint16_t flags = superblock_.mirror ? kPointerMirrored : 0;

  // Every block's contents now depend only on what was placed, so each pointer can be made from
  // the block it names, bottom up. Map blocks past the used ones are all zeros, so most check
  // alike.
  uint8_t block[kBlockSize];
  memset(block, 0, sizeof(block));
  auto zeros = check(block);
  for (uint64_t index = 0; index < mapBlocks; ++index) {
    fillMap(index, block);
    levels_[0][static_cast<size_t>(index)] = {firstNode_[0] + index, check(block), kFirstGeneration,
                                              flags, key_};
  }

  for (size_t level = 1; level < levels_.size(); ++level) {
    for (size_t index = 0; index < levels_[level].size(); ++index) {
      fillClear(firstNode_[level] + index, block);
      levels_[level][index] = {firstNode_[level] + index, check(block), kFirstGeneration, flags,
                               key_};
    }
  }

  auto nanoseconds = time * kNanoseconds;
  root_ = {};
  root_.type = kTypeDirectory;
  root_.setMode(0755);
  root_.size = kBlockSize;
  root_.modified = nanoseconds;
  root_.created = nanoseconds;
  root_.born = kFirstGeneration;
  root_.parent = kObjectRoot;
  root_.contents = kFirstGeneration;
  root_.changed = kFirstGeneration;
  root_.root = {rootBlock_, zeros, kFirstGeneration, flags, key_};
  root_.occupied = 1;
  root_.counted = true;

  checkpoint_ = {};
  checkpoint_.generation = kFirstGeneration;
  checkpoint_.key = key_;
  checkpoint_.nextObject = kObjectRoot + 1;
  checkpoint_.blocksUsed = blocksUsed();
  checkpoint_.time = nanoseconds;
  checkpoint_.features = superblock_.mirror ? kFeatureMirrored : 0;

  checkpoint_.map.type = kTypeFile;
  checkpoint_.map.levels = static_cast<uint32_t>(levels_.size() - 1);
  checkpoint_.map.size = mapSize;
  checkpoint_.map.root = levels_.back().front();

  // Numbers 0 and 1, never allocated, and the root's.
  memset(block, 0, sizeof(block));
  block[0] = 0x07;
  checkpoint_.objects.type = kTypeFile;
  checkpoint_.objects.size = 1;
  checkpoint_.objects.root = {objectsBlock_, check(block), kFirstGeneration, flags, key_};

  fillTable(block);
  checkpoint_.table.type = kTypeFile;
  checkpoint_.table.size = kEmptyTableSize;
  checkpoint_.table.root = {tableBlock_, check(block), kFirstGeneration, flags, key_};
  return true;
}

std::vector<std::pair<uint64_t, uint64_t>> EmptyVolume::runs() const {
  std::vector<std::pair<uint64_t, uint64_t>> runs{{0, used_}};
  if (auto distance = superblock_.mirror) {
    runs.emplace_back(kRootAreaBlocks + distance, used_ + distance);
  }
  runs.emplace_back(tail(), superblock_.blockCount);
  return runs;
}

uint64_t EmptyVolume::blocksUsed() const {
  uint64_t used = 0;
  for (const auto &[first, end] : runs()) {
    used += end - first;
  }
  return used;
}

void EmptyVolume::fill(uint64_t block, uint8_t into[kBlockSize]) const {
  auto count = superblock_.blockCount;
  for (auto end : {false, true}) {
    if (block == rootBlock(count, kSuperblockBlock, end)) {
      memset(into, 0, kBlockSize);
      writeSuperblock(into, superblock_);
      return;
    }

    if (block == rootBlock(count, kCheckpointFirst + (kFirstGeneration % kCheckpointCount), end)) {
      memset(into, 0, kBlockSize);
      writeCheckpoint(into, checkpoint_);
      if (cipher_) {
        encryptCheckpoint(into, block, *cipher_);
      }
      return;
    }

    // The root area's other blocks, the other slots and the key area, in the clear.
    for (uint64_t at = 0; at < kRootAreaBlocks; ++at) {
      if (block != rootBlock(count, at, end)) {
        continue;
      }
      memset(into, 0, kBlockSize);
      if (!keyArea_.empty() && (at >= kKeyAreaFirst) && (at < kKeyAreaFirst + kKeyAreaBlocks)) {
        memcpy(into, keyArea_.data() + (at - kKeyAreaFirst) * kBlockSize, kBlockSize);
      }
      return;
    }
  }

  // A copy holds what its block does as stored, encrypted under the block's tweak, so it checks
  // against the same pointer.
  auto distance = superblock_.mirror;
  if (distance && (block >= kRootAreaBlocks + distance) && (block < used_ + distance)) {
    block -= distance;
  }

  fillClear(block, into);
  if (cipher_) {
    cipher_->encrypt(block, into);
  }
}

void EmptyVolume::fillClear(uint64_t block, uint8_t into[kBlockSize]) const {
  memset(into, 0, kBlockSize);

  if (block == tableBlock_) {
    fillTable(into);
    return;
  }

  if (block == objectsBlock_) {
    into[0] = 0x07;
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

  // The other checkpoint slots, the key area, and the root directory's block, which holds no
  // records.
}

void EmptyVolume::fillMap(uint64_t index, uint8_t into[kBlockSize]) const {
  memset(into, 0, kBlockSize);

  // Every block of runs(), and no other.
  for (const auto &[from, to] : runs()) {
    for (auto block = std::max(from, index * kMapSpan);
         block < std::min(to, (index + 1) * kMapSpan); ++block) {
      auto bit = block - index * kMapSpan;
      into[bit / 8] |= static_cast<uint8_t>(1u << (bit % 8));
    }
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

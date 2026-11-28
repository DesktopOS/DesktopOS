/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs streams
 *   Desktop Core Program
 **********************************************************/
#include "stream.h"

#include <algorithm>
#include <string.h>

namespace desktop::filesystem::desktopfs {
namespace {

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

// What each kind holds after the record's header, at these offsets.
constexpr size_t kBeginMagic = 0;
constexpr size_t kBeginVersion = 8;
constexpr size_t kBeginNameLength = 12;
constexpr size_t kBeginVolume = 16;
constexpr size_t kBeginSnapshot = 32;
constexpr size_t kBeginFrom = 48;
constexpr size_t kBeginGeneration = 64;
constexpr size_t kBeginTime = 72;
constexpr size_t kBeginName = 80;

constexpr size_t kObjectNumber = 0;
constexpr size_t kObjectHow = 8;
constexpr size_t kObjectType = 10;
constexpr size_t kObjectFlags = 12;
constexpr size_t kObjectMode = 14;
constexpr size_t kObjectSize = 16;
constexpr size_t kObjectModified = 24;
constexpr size_t kObjectCreated = 32;
constexpr size_t kObjectParent = 40;
constexpr size_t kObjectLength = 48;

constexpr size_t kBlockIndex = 0;
constexpr size_t kBlockFlags = 8;
constexpr size_t kBlockCheck = 16;
constexpr size_t kBlockBytes = 32;
constexpr size_t kBlockLength = kBlockBytes + kBlockSize;

constexpr size_t kHolesFirst = 0;
constexpr size_t kHolesCount = 8;
constexpr size_t kHolesLength = 16;

constexpr size_t kRemoveLength = 8;

constexpr size_t kEndRecords = 0;
constexpr size_t kEndDigest = 8;
constexpr size_t kEndLength = kEndDigest + kDigestSize;

// The flags a block record may carry: how a compressed chunk is stored.
constexpr uint16_t kBlockStoredFlags = kPointerAlgorithmMask | kPointerStoredMask;

constexpr size_t padded(size_t length) { return (length + 7) & ~size_t{7}; }

// A record of `length` bytes after its header, appended zeroed; answers where those bytes are.
uint8_t *append(std::vector<uint8_t> &into, uint32_t kind, size_t length) {
  auto total = kStreamRecordHeader + padded(length);
  auto at = into.size();
  into.resize(at + total, 0);
  write32(into.data() + at, kind);
  write32(into.data() + at + 4, static_cast<uint32_t>(total));
  return into.data() + at + kStreamRecordHeader;
}

// The longest record of each kind, which a header may not claim more than.
size_t longest(uint32_t kind) {
  switch (kind) {
  case kStreamBegin:
    return kStreamRecordHeader + padded(kBeginName + kMaximumSnapshotName);
  case kStreamObject:
    return kStreamRecordHeader + kObjectLength;
  case kStreamBlock:
    return kStreamRecordHeader + kBlockLength;
  case kStreamHoles:
    return kStreamRecordHeader + kHolesLength;
  case kStreamRemove:
    return kStreamRecordHeader + kRemoveLength;
  case kStreamEnd:
    return kStreamRecordHeader + kEndLength;
  default:
    return 0;
  }
}

bool zero(const uint8_t *uuid) {
  return std::all_of(uuid, uuid + kUuidSize, [](uint8_t byte) { return !byte; });
}
} // namespace

bool StreamBegin::full() const { return zero(from); }

void writeStreamBegin(std::vector<uint8_t> &into, const StreamBegin &from) {
  auto length = std::min(from.name.size(), kMaximumSnapshotName);
  auto *at = append(into, kStreamBegin, kBeginName + length);
  memcpy(at + kBeginMagic, kStreamMagic, sizeof(kStreamMagic));
  write32(at + kBeginVersion, kStreamVersion);
  write16(at + kBeginNameLength, static_cast<uint16_t>(length));
  memcpy(at + kBeginVolume, from.volume, kUuidSize);
  memcpy(at + kBeginSnapshot, from.snapshot, kUuidSize);
  memcpy(at + kBeginFrom, from.from, kUuidSize);
  write64(at + kBeginGeneration, from.generation);
  write64(at + kBeginTime, from.time);
  memcpy(at + kBeginName, from.name.data(), length);
}

void writeStreamObject(std::vector<uint8_t> &into, const StreamObject &from) {
  auto *at = append(into, kStreamObject, kObjectLength);
  write64(at + kObjectNumber, from.number);
  write16(at + kObjectHow, from.how);
  write16(at + kObjectType, from.header.type);
  write16(at + kObjectFlags, from.header.flags);
  write16(at + kObjectMode, from.header.mode());
  write64(at + kObjectSize, from.header.size);
  write64(at + kObjectModified, from.header.modified);
  write64(at + kObjectCreated, from.header.created);
  write64(at + kObjectParent, from.header.parent);
}

void writeStreamBlock(std::vector<uint8_t> &into, const StreamBlock &from) {
  auto *at = append(into, kStreamBlock, kBlockLength);
  write64(at + kBlockIndex, from.index);
  write16(at + kBlockFlags, from.flags & kBlockStoredFlags);
  write64(at + kBlockCheck, from.check.low);
  write64(at + kBlockCheck + 8, from.check.high);
  memcpy(at + kBlockBytes, from.bytes, kBlockSize);
}

void writeStreamHoles(std::vector<uint8_t> &into, const StreamHoles &from) {
  auto *at = append(into, kStreamHoles, kHolesLength);
  write64(at + kHolesFirst, from.first);
  write64(at + kHolesCount, from.count);
}

void writeStreamRemove(std::vector<uint8_t> &into, uint64_t number) {
  write64(append(into, kStreamRemove, kRemoveLength), number);
}

void writeStreamEnd(std::vector<uint8_t> &into, const StreamEnd &from) {
  auto *at = append(into, kStreamEnd, kEndLength);
  write64(at + kEndRecords, from.records);
  memcpy(at + kEndDigest, from.digest, kDigestSize);
}

bool readStreamRecord(const uint8_t *at, size_t available, uint32_t &kind, size_t &length) {
  if (available < kStreamRecordHeader) {
    return false;
  }
  kind = read32(at);
  length = read32(at + 4);
  return (length >= kStreamRecordHeader) && !(length % 8) && (length <= longest(kind));
}

bool readStreamBegin(const uint8_t *record, size_t length, StreamBegin &into) {
  if (length < kStreamRecordHeader + kBeginName) {
    return false;
  }
  const auto *at = record + kStreamRecordHeader;
  auto named = read16(at + kBeginNameLength);
  if (memcmp(at + kBeginMagic, kStreamMagic, sizeof(kStreamMagic)) ||
      (read32(at + kBeginVersion) != kStreamVersion) || !named || (named > kMaximumSnapshotName) ||
      (length != kStreamRecordHeader + padded(kBeginName + named))) {
    return false;
  }
  memcpy(into.volume, at + kBeginVolume, kUuidSize);
  memcpy(into.snapshot, at + kBeginSnapshot, kUuidSize);
  memcpy(into.from, at + kBeginFrom, kUuidSize);
  into.generation = read64(at + kBeginGeneration);
  into.time = read64(at + kBeginTime);
  into.name.assign(reinterpret_cast<const char *>(at + kBeginName), named);
  return !zero(into.volume) && !zero(into.snapshot) && memcmp(into.snapshot, into.from, kUuidSize);
}

bool readStreamObject(const uint8_t *record, size_t length, StreamObject &into) {
  if (length != kStreamRecordHeader + kObjectLength) {
    return false;
  }
  const auto *at = record + kStreamRecordHeader;
  into = {};
  into.number = read64(at + kObjectNumber);
  into.how = read16(at + kObjectHow);
  into.header.type = read16(at + kObjectType);
  into.header.flags = read16(at + kObjectFlags);
  into.header.setMode(read16(at + kObjectMode));
  into.header.size = read64(at + kObjectSize);
  into.header.modified = read64(at + kObjectModified);
  into.header.created = read64(at + kObjectCreated);
  into.header.parent = read64(at + kObjectParent);

  // The deepest tree a volume holds bounds how long an object can be.
  auto types = (into.header.type == kTypeFile) || (into.header.type == kTypeDirectory) ||
               (into.header.type == kTypeSymlink);
  return (into.how <= kStreamNew) && types && (into.number >= kObjectRoot) &&
         ((into.number != kObjectRoot) ||
          ((into.header.type == kTypeDirectory) && (into.how != kStreamNew))) &&
         levelsHold(kMaximumLevels, into.header.blocks()) && into.header.parent &&
         !(into.header.flags & ~kFlagCompressed);
}

bool readStreamBlock(const uint8_t *record, size_t length, StreamBlock &into) {
  if (length != kStreamRecordHeader + kBlockLength) {
    return false;
  }
  const auto *at = record + kStreamRecordHeader;
  into.index = read64(at + kBlockIndex);
  into.flags = read16(at + kBlockFlags);
  into.check.low = read64(at + kBlockCheck);
  into.check.high = read64(at + kBlockCheck + 8);
  into.bytes = at + kBlockBytes;
  return !(into.flags & ~kBlockStoredFlags);
}

bool readStreamHoles(const uint8_t *record, size_t length, StreamHoles &into) {
  if (length != kStreamRecordHeader + kHolesLength) {
    return false;
  }
  const auto *at = record + kStreamRecordHeader;
  into.first = read64(at + kHolesFirst);
  into.count = read64(at + kHolesCount);
  return into.count && (into.first + into.count > into.first);
}

bool readStreamRemove(const uint8_t *record, size_t length, uint64_t &number) {
  if (length != kStreamRecordHeader + kRemoveLength) {
    return false;
  }
  number = read64(record + kStreamRecordHeader);
  return number >= kFirstObject;
}

bool readStreamEnd(const uint8_t *record, size_t length, StreamEnd &into) {
  if (length != kStreamRecordHeader + kEndLength) {
    return false;
  }
  const auto *at = record + kStreamRecordHeader;
  into.records = read64(at + kEndRecords);
  memcpy(into.digest, at + kEndDigest, kDigestSize);
  return true;
}
} // namespace desktop::filesystem::desktopfs

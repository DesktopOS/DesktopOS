/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Cirrus Logic HALO DSP firmware, tunings and calibration
 *   Desktop Drivers
 **********************************************************/
#include "cirrusdsp.h"

#include <cstring>

namespace desktop::intelaudio::halo {
namespace {
// Where each memory starts on a CS35L56.
constexpr uint32_t kPmPackedBase = 0x3800000, kXmPackedBase = 0x2000000, kYmPackedBase = 0x2c00000,
                   kXmBase = 0x2800000, kYmBase = 0x3400000;
// A firmware file's region types besides the memories.
constexpr uint8_t kAbsolute = 0xf0, kAlgorithmData = 0xf2, kMetadata = 0xfc, kNameText = 0xfe,
                  kInfoText = 0xff;
// A firmware file's control types, and the flag marking a control the system owns.
constexpr uint16_t kBytes = 4, kAcked = 0x1000, kHostEvent = 0x1001, kHostBuffer = 0x1002,
                   kFirmwareEvent = 0x1004, kSystem = 0x8000;
// A tuning's block types beyond the memories: the text and absolute types shifted up a byte, and
// the "long" memory types whose offset is the block's 32-bit one.
constexpr uint16_t kLongXm = 0xf405, kLongYm = 0xf406, kLongXmPacked = 0xf411,
                   kLongYmPacked = 0xf412;
constexpr uint8_t kHalo = 4;

uint16_t le16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t *p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
uint64_t le64(const uint8_t *p) { return le32(p) | uint64_t(le32(p + 4)) << 32; }
uint32_t be32(const uint8_t *p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

// Reads a length-prefixed string of a firmware file's algorithm data: a one- or two-byte length,
// the characters, and padding to the next four bytes. Advances `at`; false if it overruns `end`.
bool string(const uint8_t *&at, const uint8_t *end, unsigned prefix, std::string *text) {
  if (end - at < 4)
    return false;
  size_t length = prefix == 1 ? at[0] : le16(at);
  size_t field = (length + prefix + 3) & ~size_t{3};
  if (field > size_t(end - at))
    return false;
  if (text)
    text->assign(reinterpret_cast<const char *>(at + prefix), length);
  at += field;
  return true;
}

// An algorithm data region: the algorithm and the controls it has.
const char *parseAlgorithm(const uint8_t *data, size_t length, Firmware &firmware) {
  const uint8_t *at = data, *end = data + length;
  if (length < 4)
    return "an algorithm region is truncated";
  auto id = le32(at);
  at += 4;
  if (!string(at, end, 1, nullptr) || !string(at, end, 2, nullptr) || end - at < 4)
    return "an algorithm region is truncated";
  auto count = le32(at);
  at += 4;
  for (uint32_t index = 0; index < count; ++index) {
    if (end - at < 8)
      return "a coefficient is truncated";
    auto offset = le16(at), memory = le16(at + 2);
    auto size = le32(at + 4);
    at += 8;
    if (size > size_t(end - at))
      return "a coefficient overruns its algorithm region";
    auto *next = at + size;
    Coefficient coefficient{.algorithm = id, .memory = memory, .offset = offset};
    if (!string(at, next, 1, &coefficient.name) || !string(at, next, 1, nullptr) ||
        !string(at, next, 2, nullptr) || next - at < 8)
      return "a coefficient is truncated";
    auto type = le16(at);
    coefficient.flags = le16(at + 2);
    coefficient.length = le32(at + 4);
    at = next;
    switch (type) {
    case kAcked:
      if (coefficient.flags & kSystem)
        continue;
      break;
    case kBytes:
    case kHostEvent:
    case kHostBuffer:
    case kFirmwareEvent:
      break;
    default:
      return "a coefficient has an unknown control type";
    }
    firmware.coefficients.push_back(std::move(coefficient));
  }
  return nullptr;
}

// The register a write starts at must be one, and what it writes whole registers.
bool whole(uint32_t address, size_t length) { return !(address % 4) && !(length % 4); }
} // namespace

uint32_t address(uint16_t memory, uint32_t offset) {
  switch (memory) {
  case kXm:
    return kXmBase + offset * 4;
  case kYm:
    return kYmBase + offset * 4;
  case kXmPacked:
    return (kXmPackedBase + offset * 3) & ~3u;
  case kYmPacked:
    return (kYmPackedBase + offset * 3) & ~3u;
  case kPmPacked:
    return kPmPackedBase + offset * 5;
  default:
    return 0;
  }
}

const char *parseFirmware(std::span<const uint8_t> file, Firmware &firmware) {
  // The header (magic, length, revision, core, format), the memory sizes and the footer
  // (timestamp, checksum), which the header's length must end at.
  constexpr size_t kHeader = 12, kSizes = 16, kFooter = 12;
  firmware = {};
  auto *data = file.data();
  if (file.size() < kHeader + kSizes + kFooter || memcmp(data, "WMFW", 4))
    return "it is not a firmware file";
  if (data[10] != kHalo)
    return "it is not for a HALO core";
  if (data[11] != 3)
    return "its format is not 3";
  if (le32(data + 4) != kHeader + kSizes + kFooter)
    return "its header has the wrong length";
  firmware.timestamp = le64(data + kHeader + kSizes);
  size_t at = kHeader + kSizes + kFooter;
  while (at < file.size()) {
    if (file.size() - at < 8)
      return "a region header is truncated";
    auto offset = le32(data + at) & 0xffffff;
    auto type = data[at + 3];
    auto length = le32(data + at + 4);
    if (length > file.size() - at - 8)
      return "a region overruns the file";
    auto *region = data + at + 8;
    uint32_t target = 0;
    switch (type) {
    case kInfoText:
    case kNameText:
    case kMetadata:
      break;
    case kAlgorithmData:
      if (auto *refused = parseAlgorithm(region, length, firmware))
        return refused;
      break;
    case kAbsolute:
      target = offset;
      break;
    case kXm:
    case kYm:
    case kPmPacked:
    case kXmPacked:
    case kYmPacked:
      target = address(type, offset);
      break;
    default:
      return "it has a region of an unknown type";
    }
    if (target) {
      if (!whole(target, length))
        return "a region does not write whole registers";
      firmware.writes.push_back({target, {region, length}});
    }
    at += 8 + size_t{length};
  }
  return nullptr;
}

const Algorithm *Algorithms::find(uint32_t id) const {
  for (const auto &each : list)
    if (each.id == id)
      return &each;
  return nullptr;
}

uint32_t Algorithms::base(uint32_t algorithm, uint16_t memory) const {
  auto *found = find(algorithm);
  if (!found)
    return 0;
  switch (memory) {
  case kXm:
  case kXmPacked:
    return address(memory, found->xm);
  case kYm:
  case kYmPacked:
    return address(memory, found->ym);
  default:
    return 0;
  }
}

const char *parseHeader(std::span<const uint8_t> header, Algorithms &algorithms, uint32_t &count) {
  // Core, block revision, vendor, firmware ID and version; XM base and size, YM base and size;
  // the number of algorithms.
  if (header.size() < kHeaderBytes)
    return "the algorithm list's header is truncated";
  auto *data = header.data();
  algorithms = {};
  algorithms.vendor = be32(data + 8);
  algorithms.list.push_back({be32(data + 12), be32(data + 16), be32(data + 20), be32(data + 28)});
  count = be32(data + 36);
  if (!count || count > 1024)
    return "the algorithm count is not plausible";
  return nullptr;
}

const char *parseList(std::span<const uint8_t> list, uint32_t count, Algorithms &algorithms) {
  if (list.size() < count * kAlgorithmBytes + 4)
    return "the algorithm list is truncated";
  auto *data = list.data();
  if (be32(data + count * kAlgorithmBytes) != kListEnd)
    return "the algorithm list does not end where its header says";
  for (uint32_t index = 0; index < count; ++index) {
    // ID, version, XM base and size, YM base and size.
    auto *entry = data + index * kAlgorithmBytes;
    algorithms.list.push_back({be32(entry), be32(entry + 4), be32(entry + 8), be32(entry + 16)});
  }
  return nullptr;
}

uint32_t controlAddress(const Firmware &firmware, const Algorithms &algorithms, uint32_t algorithm,
                        uint16_t memory, std::string_view name) {
  auto *found = algorithms.find(algorithm);
  if (!found)
    return 0;
  for (const auto &each : firmware.coefficients) {
    if (each.algorithm != algorithm || each.memory != memory || each.name != name)
      continue;
    auto base = memory == kXm || memory == kXmPacked ? found->xm : found->ym;
    return address(memory, base + each.offset);
  }
  return 0;
}

const char *parseTuning(std::span<const uint8_t> file, const Algorithms &algorithms,
                        Tuning &tuning) {
  // The header: magic, the length of the header (where blocks start), the version in the low three
  // bytes of the next word with the file's revision in its top byte, and the core.
  constexpr size_t kHeader = 16, kBlock = 20;
  tuning = {};
  auto *data = file.data();
  if (file.size() < kHeader || memcmp(data, "WMDR", 4))
    return "it is not a tuning file";
  auto revision = data[11];
  if (revision < 1 || revision > 3)
    return "its format is not 1 to 3";
  tuning.version = le32(data + 8) & 0xffffff;
  size_t at = le32(data + 4);
  if (at < kHeader)
    return "its header has the wrong length";
  while (at < file.size()) {
    // Offset, type, algorithm, its version, the 32-bit offset of a long block, and the length.
    if (file.size() - at < kBlock)
      return "a block header is truncated";
    uint32_t offset = le16(data + at);
    auto type = le16(data + at + 2);
    auto algorithm = le32(data + at + 4);
    auto length = le32(data + at + 16);
    if (length > file.size() - at - kBlock)
      return "a block overruns the file";
    auto *block = data + at + kBlock;
    uint32_t target = 0;
    switch (type) {
    case kNameText << 8:
    case kInfoText << 8:
    case kMetadata << 8:
      break;
    case kAbsolute << 8:
      // Old files put the firmware's global coefficients here, which on a HALO core have no
      // memory to go to.
      if (algorithm == algorithms.list.front().id && !offset)
        ++tuning.unplaced;
      else
        target = offset;
      break;
    case kLongXm:
    case kLongYm:
    case kLongXmPacked:
    case kLongYmPacked:
      offset = le32(data + at + 12);
      type &= 0xff;
      [[fallthrough]];
    case kXm:
    case kYm:
    case kXmPacked:
    case kYmPacked:
      if (auto base = algorithms.base(algorithm, type))
        target = base + offset;
      else
        ++tuning.unplaced;
      break;
    default:
      ++tuning.unplaced;
      break;
    }
    if (target) {
      if (!whole(target, length))
        return "a block does not write whole registers";
      tuning.writes.push_back({target, {block, length}});
    }
    at += (kBlock + size_t{length} + 3) & ~size_t{3};
  }
  return nullptr;
}

uint64_t siliconId(std::span<const uint8_t, 12> otp) {
  // X, wafer, two bytes of test data, three of lot, Y, three unused, and the DVS.
  auto x = otp[0], wafer = otp[1], y = otp[7], dvs = otp[11];
  uint64_t lot = uint32_t(otp[6]) | uint32_t(otp[5]) << 8 | uint32_t(otp[4]) << 16;
  return lot << 32 | (uint32_t(x) | uint32_t(y) << 8 | uint32_t(wafer) << 16 | uint32_t(dvs) << 24);
}

const char *findCalibration(std::span<const uint8_t> variable, uint64_t target, unsigned index,
                            Calibration &calibration) {
  // The size and the number of entries; then each entry: the amplifier's ID and the time of the
  // calibration, both as two 32-bit halves, the ambient temperature, the status and the
  // resistance.
  constexpr size_t kHeader = 8, kEntry = 20;
  if (variable.size() < kHeader)
    return "the calibration data is truncated";
  auto *data = variable.data();
  auto count = le32(data + 4);
  if (count > (variable.size() - kHeader) / kEntry)
    return "the calibration data is shorter than its count";
  auto entry = [&](unsigned at) {
    auto *each = data + kHeader + size_t{at} * kEntry;
    return Calibration{.target = le32(each) | uint64_t(le32(each + 4)) << 32,
                       .ambient = static_cast<int8_t>(each[16]),
                       .status = each[17],
                       .resistance = le16(each + 18)};
  };
  auto calibrated = [&](unsigned at) {
    auto *each = data + kHeader + size_t{at} * kEntry;
    return le32(each + 8) || le32(each + 12);
  };
  for (unsigned at = 0; at < count; ++at) {
    auto each = entry(at);
    if (calibrated(at) && each.target && each.target == target) {
      calibration = each;
      return nullptr;
    }
  }
  if (index < count && calibrated(index) && !entry(index).target) {
    calibration = entry(index);
    return nullptr;
  }
  return "no entry is for this amplifier";
}
} // namespace desktop::intelaudio::halo

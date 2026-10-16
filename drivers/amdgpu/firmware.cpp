/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU firmware images
 *   Desktop Drivers
 **********************************************************/
#include "firmware.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace desktop::amdgpu {
namespace {

// amdgpu_ucode.h's common_firmware_header, little-endian as the machine is.
struct CommonHeader {
  uint32_t sizeBytes;
  uint32_t headerSizeBytes;
  uint16_t headerVersionMajor;
  uint16_t headerVersionMinor;
  uint16_t ipVersionMajor;
  uint16_t ipVersionMinor;
  uint32_t ucodeVersion;
  uint32_t ucodeSizeBytes;
  uint32_t ucodeArrayOffsetBytes;
  uint32_t crc32;
};
static_assert(sizeof(CommonHeader) == 32);

// Larger than any file this driver loads; the compute firmware, the largest, is 268 KB.
constexpr long kLargestFile = 4 << 20;
} // namespace

Firmware Firmware::read(const std::string &prefix, const std::string &name) {
  Firmware firmware;
  firmware.path_ = std::string(kFirmwareDirectory) + "/" + prefix + "_" + name + ".bin";

  auto *file = fopen(firmware.path_.c_str(), "rb");
  if (!file) {
    firmware.error_ = std::string("it could not be opened: ") + strerror(errno);
    return firmware;
  }

  fseek(file, 0, SEEK_END);
  auto size = ftell(file);
  fseek(file, 0, SEEK_SET);
  if ((size < static_cast<long>(sizeof(CommonHeader))) || (size > kLargestFile)) {
    fclose(file);
    firmware.error_ = "its size is implausible for a firmware file";
    return firmware;
  }

  firmware.bytes_.resize(static_cast<size_t>(size));
  auto got = fread(firmware.bytes_.data(), 1, firmware.bytes_.size(), file);
  fclose(file);
  if (got != firmware.bytes_.size()) {
    firmware.error_ = "it could not be read whole";
    return firmware;
  }

  CommonHeader header;
  memcpy(&header, firmware.bytes_.data(), sizeof(header));

  // amdgpu_ucode_validate's one check, and the bounds the image must fit inside. The header's CRC
  // is not checked: amdgpu does not, and it is not a CRC-32 of the image.
  if (header.sizeBytes != firmware.bytes_.size()) {
    firmware.error_ = "its header gives a different size";
    return firmware;
  }

  if ((header.ucodeArrayOffsetBytes > header.sizeBytes) ||
      (header.ucodeSizeBytes > header.sizeBytes - header.ucodeArrayOffsetBytes)) {
    firmware.error_ = "its header places the image outside the file";
    return firmware;
  }

  firmware.headerMajor_ = header.headerVersionMajor;
  firmware.headerMinor_ = header.headerVersionMinor;
  firmware.version_ = header.ucodeVersion;
  firmware.ucodeSize_ = header.ucodeSizeBytes;
  firmware.ucodeOffset_ = header.ucodeArrayOffsetBytes;
  return firmware;
}

uint32_t Firmware::word(size_t offset) const {
  uint32_t value = 0;
  if ((offset <= bytes_.size()) && (bytes_.size() - offset >= sizeof(value))) {
    memcpy(&value, bytes_.data() + offset, sizeof(value));
  }
  return value;
}

std::span<const uint8_t> Firmware::slice(size_t offset, size_t size) const {
  if ((offset > bytes_.size()) || (size > bytes_.size() - offset)) {
    return {};
  }
  return std::span<const uint8_t>(bytes_).subspan(offset, size);
}

std::span<const uint8_t> Firmware::ucode() const {
  return std::span<const uint8_t>(bytes_).subspan(ucodeOffset_, ucodeSize_);
}
} // namespace desktop::amdgpu

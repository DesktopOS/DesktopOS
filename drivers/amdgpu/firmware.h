/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU firmware images
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace desktop::amdgpu {

// Where the system volume keeps the GPU firmware. See firmware/README.md.
inline constexpr const char *kFirmwareDirectory = "/Desktop/Firmware/amdgpu";

// One firmware file, read whole and checked as amdgpu checks it: its header's size is the file's.
// The header is amdgpu_ucode.h's common_firmware_header, which every file starts with; the image
// the engine runs is `ucode()`.
class Firmware {
public:
  // Reads `<kFirmwareDirectory>/<prefix>_<name>.bin`. Check `valid()`; `error()` says why not.
  static Firmware read(const std::string &prefix, const std::string &name);

  bool valid() const { return error_.empty(); }
  const std::string &error() const { return error_; }
  const std::string &path() const { return path_; }

  uint16_t headerMajor() const { return headerMajor_; }
  uint16_t headerMinor() const { return headerMinor_; }
  uint32_t version() const { return version_; }
  std::span<const uint8_t> ucode() const;
  std::span<const uint8_t> bytes() const { return bytes_; }
  uint32_t ucodeOffset() const { return ucodeOffset_; }
  uint32_t ucodeSize() const { return ucodeSize_; }

  // A header field past the common header, as the file's own header version lays it out, or zero
  // beyond the file.
  uint32_t word(size_t offset) const;

  // Bytes of the file, or an empty span if any part is outside it.
  std::span<const uint8_t> slice(size_t offset, size_t size) const;

private:
  std::string path_;
  std::string error_;
  std::vector<uint8_t> bytes_;
  uint16_t headerMajor_ = 0;
  uint16_t headerMinor_ = 0;
  uint32_t version_ = 0;
  uint32_t ucodeSize_ = 0;
  uint32_t ucodeOffset_ = 0;
};
} // namespace desktop::amdgpu

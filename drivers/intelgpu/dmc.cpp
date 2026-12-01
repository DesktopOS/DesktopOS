/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display microcontroller firmware
 *   Desktop Drivers
 **********************************************************/
#include "dmc.h"

#include <algorithm>

// Layouts and checks follow Linux's intel_dmc.c (MIT): struct intel_css_header,
// intel_package_header with its fw_info entries, and intel_dmc_header_v3.
namespace desktop::intel_gpu::dmc {
namespace {
uint32_t u32(std::span<const uint8_t> bytes, size_t at) {
  return (at + 4 <= bytes.size()) ? (bytes[at] | (bytes[at + 1] << 8) | (bytes[at + 2] << 16) |
                                     (static_cast<uint32_t>(bytes[at + 3]) << 24))
                                  : 0;
}

constexpr size_t kCssSize = 128;
constexpr size_t kCssHeaderLength = 0x04;
constexpr size_t kCssVersion = 0x58;
constexpr size_t kPackageEntries = 0x0c;
constexpr size_t kPackageInfo = 0x10;
constexpr size_t kInfoSize = 12;
constexpr size_t kHeaderV3Size = 256;
constexpr size_t kMaxProgramBytes = 0x8000;
constexpr unsigned kMaxRegisters = 20;

// Where each DMC's program and registers may go (dmc_mmio_addr_sanity_check and the ranges
// intel_dmc.c gives display 13 and later).
struct Range {
  uint32_t start;
  uint32_t end;
};
constexpr Range kProgramRanges[kIdentifiers] = {{0x80000, 0x86fff},
                                                {0x90000, 0x96fff},
                                                {0x98000, 0x9efff},
                                                {0x52000, 0x53fff},
                                                {0x59000, 0x5afff}};
constexpr Range kMainRegisters = {0x8f000, 0x8ffff};
constexpr Range kPipeRegisters = {0x5f000, 0x5ffff};

bool isEventControl(unsigned identifier, uint32_t address) {
  for (unsigned handler = 0; handler < kHandlers; ++handler) {
    if (address == handlerControl(identifier, handler)) {
      return true;
    }
  }
  return false;
}

bool parseImage(std::span<const uint8_t> file, size_t at, unsigned identifier, Image &image,
                std::string &failure) {
  auto header = file.subspan(std::min(at, file.size()));
  if (header.size() < kHeaderV3Size) {
    failure = "an image's header is past the file's end";
    return false;
  }
  if ((header[4] != kHeaderV3Size / 4) || (header[5] != 3)) {
    failure = "an image's header is not version 3";
    return false;
  }
  size_t bytes = size_t{u32(header, 0x0c)} * 4;
  image.start = u32(header, 0x14);
  auto count = u32(header, 0x5c);
  if (!bytes || (bytes > kMaxProgramBytes) || (bytes > header.size() - kHeaderV3Size)) {
    failure = "an image's program is empty, too large or past the file's end";
    return false;
  }
  const auto &range = kProgramRanges[identifier];
  if ((image.start < range.start) || (image.start + bytes - 1 > range.end)) {
    failure = "an image's program is outside its DMC's memory";
    return false;
  }
  if (!count || (count > kMaxRegisters)) {
    failure = "an image has no registers or too many";
    return false;
  }
  const auto &allowed = (identifier == kMain) ? kMainRegisters : kPipeRegisters;
  for (unsigned index = 0; index < count; ++index) {
    auto address = u32(header, 0x60 + 4 * index);
    auto value = u32(header, 0xb0 + 4 * index);
    if ((address < allowed.start) || (address > allowed.end)) {
      failure = "an image writes a register outside its DMC's";
      return false;
    }
    if ((identifier != kMain) && isEventControl(identifier, address)) {
      value = disabledEvent(value);
    }
    image.registers.emplace_back(address, value);
  }
  image.program.resize(bytes / 4);
  for (size_t index = 0; index < image.program.size(); ++index) {
    image.program[index] = u32(header, kHeaderV3Size + 4 * index);
  }
  image.present = true;
  return true;
}
} // namespace

std::optional<Firmware> parse(std::span<const uint8_t> file, std::string &failure) {
  if ((file.size() < kCssSize) || (u32(file, kCssHeaderLength) * 4 != kCssSize)) {
    failure = "its CSS header is not one";
    return std::nullopt;
  }
  Firmware firmware;
  firmware.version = u32(file, kCssVersion);

  auto package = file.subspan(kCssSize);
  if (package.size() < kPackageInfo) {
    failure = "its package header is past its end";
    return std::nullopt;
  }
  size_t maxEntries = (package[1] == 1) ? 20 : (package[1] == 2) ? 32 : 0;
  size_t length = size_t{package[0]} * 4;
  if (!maxEntries || (length != kPackageInfo + maxEntries * kInfoSize) ||
      (length > package.size())) {
    failure = "its package header is of no version this driver reads";
    return std::nullopt;
  }
  auto entries = std::min<size_t>(u32(package, kPackageEntries), maxEntries);
  auto images = kCssSize + length;
  for (size_t entry = 0; entry < entries; ++entry) {
    auto info = package.subspan(kPackageInfo + entry * kInfoSize, kInfoSize);
    unsigned identifier = (package[1] == 1) ? kMain : info[1];
    if ((identifier >= kIdentifiers) || firmware.images[identifier].present) {
      continue;
    }
    // Every stepping only; see parse's comment.
    if ((info[2] != '*') || (info[3] != '*')) {
      continue;
    }
    auto at = images + size_t{u32(info, 4)} * 4;
    std::string imageFailure;
    if (!parseImage(file, at, identifier, firmware.images[identifier], imageFailure)) {
      firmware.images[identifier] = {};
      if (identifier == kMain) {
        failure = "its main DMC: " + imageFailure;
        return std::nullopt;
      }
    }
  }
  if (!firmware.images[kMain].present) {
    failure = "it has no main DMC for every stepping";
    return std::nullopt;
  }
  return firmware;
}
} // namespace desktop::intel_gpu::dmc

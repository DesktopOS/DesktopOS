/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   An archive of firmware
 *   Desktop Drivers
 **********************************************************/
#include "archive.h"

#include <algorithm>
#include <array>
#include <cstddef>

namespace desktop::drivers {
namespace {
// A tar archive is blocks: a header, then the file's contents, and so on to a block of zeroes.
constexpr size_t kBlock = 512;

// A header's fields, in text, numbers in octal.
struct Field {
  size_t offset;
  size_t size;
};
constexpr Field kName = {0, 100};
constexpr Field kSize = {124, 12};
constexpr Field kChecksum = {148, 8};
constexpr size_t kType = 156;
constexpr Field kLink = {157, 100};
constexpr Field kMagic = {257, 5};
constexpr Field kPrefix = {345, 155};

constexpr char kFile = '0';
constexpr char kOldFile = '\0';
constexpr char kHardLink = '1';
constexpr char kSymbolicLink = '2';

std::string_view text(std::span<const uint8_t> header, Field field) {
  auto start = reinterpret_cast<const char *>(header.data() + field.offset);
  return {start, static_cast<size_t>(std::find(start, start + field.size, '\0') - start)};
}

std::optional<uint64_t> number(std::span<const uint8_t> header, Field field) {
  uint64_t value = 0;
  auto any = false;
  for (auto character : text(header, field)) {
    if (character == ' ') {
      if (any) {
        break;
      }
      continue;
    }
    if ((character < '0') || (character > '7')) {
      return std::nullopt;
    }
    value = value * 8 + static_cast<uint64_t>(character - '0');
    any = true;
  }
  return any ? std::optional(value) : std::nullopt;
}

// The sum of the header's bytes, with its own field counted as spaces.
uint64_t checksum(std::span<const uint8_t> header) {
  uint64_t sum = 0;
  for (size_t i = 0; i < kBlock; ++i) {
    auto own = (i >= kChecksum.offset) && (i < kChecksum.offset + kChecksum.size);
    sum += own ? ' ' : header[i];
  }
  return sum;
}

// Names relative to the archive, whether or not they say so.
std::string_view plain(std::string_view name) {
  return name.starts_with("./") ? name.substr(2) : name;
}
} // namespace

bool Archive::index(uint64_t size, const Reader &read) {
  files_.clear();
  std::array<uint8_t, kBlock> header;
  for (uint64_t at = 0; (at < size) && (size - at >= kBlock);) {
    if (!read(at, header)) {
      return false;
    }
    at += kBlock;
    if (std::all_of(header.begin(), header.end(), [](uint8_t byte) { return !byte; })) {
      return true;
    }

    auto length = number(header, kSize);
    if (!length || (number(header, kChecksum) != checksum(header)) || (*length > size - at)) {
      return false;
    }
    std::string name(text(header, kName));
    auto prefix = text(header, kPrefix);
    if ((text(header, kMagic) == "ustar") && !prefix.empty()) {
      name = std::string(prefix) + "/" + name;
    }

    auto type = static_cast<char>(header[kType]);
    if ((type == kFile) || (type == kOldFile)) {
      files_[std::string(plain(name))] = {at, *length};
    } else if ((type == kHardLink) || (type == kSymbolicLink)) {
      // A hard link names a file by its path in the archive, and a symbolic one from where it is.
      std::string target(plain(text(header, kLink)));
      if ((type == kSymbolicLink) && (name.rfind('/') != std::string::npos)) {
        target = std::string(plain(name.substr(0, name.rfind('/') + 1))) + target;
      }
      if (auto found = files_.find(target); found != files_.end()) {
        files_[std::string(plain(name))] = found->second;
      }
    }
    at += std::min((*length + kBlock - 1) / kBlock * kBlock, size - at);
  }
  return false;
}

std::optional<Archive::File> Archive::find(std::string_view name) const {
  auto found = files_.find(name);
  return (found != files_.end()) ? std::optional(found->second) : std::nullopt;
}
} // namespace desktop::drivers

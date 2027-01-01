/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's wireless firmware
 *   Desktop Drivers
 **********************************************************/
#include "archive.h"

#include <algorithm>
#include <optional>

namespace desktop::bwfm {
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

bool Archive::read(std::span<const uint8_t> bytes) {
  files_.clear();
  for (size_t at = 0; at + kBlock <= bytes.size();) {
    auto header = bytes.subspan(at, kBlock);
    at += kBlock;
    if (std::all_of(header.begin(), header.end(), [](uint8_t byte) { return !byte; })) {
      return true;
    }

    auto size = number(header, kSize);
    if (!size || (number(header, kChecksum) != checksum(header)) || (*size > bytes.size() - at)) {
      return false;
    }
    std::string name(text(header, kName));
    auto prefix = text(header, kPrefix);
    if ((text(header, kMagic) == "ustar") && !prefix.empty()) {
      name = std::string(prefix) + "/" + name;
    }

    auto type = static_cast<char>(header[kType]);
    if ((type == kFile) || (type == kOldFile)) {
      files_[std::string(plain(name))] = bytes.subspan(at, *size);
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
    at += std::min<size_t>((*size + kBlock - 1) / kBlock * kBlock, bytes.size() - at);
  }
  return false;
}

std::span<const uint8_t> Archive::find(std::string_view name) const {
  auto found = files_.find(name);
  return (found != files_.end()) ? found->second : std::span<const uint8_t>();
}
} // namespace desktop::bwfm

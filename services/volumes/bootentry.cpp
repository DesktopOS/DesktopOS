/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The firmware's boot entries
 **********************************************************/
#include "bootentry.h"

#include "guidtable.h"
#include <algorithm>
#include <cstring>

namespace desktop::volumes {
namespace {

constexpr uint32_t kActive = 1;

// The attributes and the device path's length, before the description.
constexpr size_t kHeaderSize = 6;

// A device path's nodes: a type, a subtype, and a length that includes these four bytes.
constexpr size_t kNodeSize = 4;
constexpr uint8_t kMedia = 4;
constexpr uint8_t kHardDrive = 1;
constexpr uint8_t kFilePath = 4;
constexpr uint8_t kEnd = 0x7f;
constexpr uint8_t kEndEntire = 0xff;

// Within a hard drive node.
constexpr size_t kHardDriveSize = 42;
constexpr size_t kNumberOffset = 4;
constexpr size_t kFirstOffset = 8;
constexpr size_t kCountOffset = 16;
constexpr size_t kUniqueOffset = 24;
constexpr size_t kFormatOffset = 40;
constexpr size_t kSignatureTypeOffset = 41;
constexpr uint8_t kFormatGpt = 2;
constexpr uint8_t kSignatureGuid = 2;

size_t readShort(const uint8_t *from) { return from[0] | static_cast<size_t>(from[1]) << 8; }

void writeShort(uint8_t *to, size_t value) {
  to[0] = static_cast<uint8_t>(value);
  to[1] = static_cast<uint8_t>(value >> 8);
}

// The units before the first zero, of at most `units`.
size_t terminated(const uint8_t *from, size_t units) {
  size_t at = 0;
  while ((at < units) && readShort(from + 2 * at)) {
    ++at;
  }
  return at;
}

char lower(char character) {
  return ((character >= 'A') && (character <= 'Z')) ? static_cast<char>(character + ('a' - 'A'))
                                                    : character;
}

std::string_view relative(std::string_view path) {
  return (!path.empty() && (path.front() == '\\')) ? path.substr(1) : path;
}
} // namespace

bool readBootEntry(const uint8_t *from, size_t size, BootEntry &entry) {
  entry = {};
  if (size < kHeaderSize + 2) {
    return false;
  }

  auto units = (size - kHeaderSize) / 2;
  auto length = terminated(from + kHeaderSize, units);
  if (length == units) {
    return false;
  }
  auto at = kHeaderSize + 2 * (length + 1);
  auto pathSize = readShort(from + 4);
  if (pathSize > size - at) {
    return false;
  }
  entry.active = (readLittle(from) & kActive) != 0;
  entry.description = utf16Text(from + kHeaderSize, length);

  // The first device path is the loader's; a second is the vendor's own.
  auto onPartition = false;
  for (auto end = at + pathSize; end - at >= kNodeSize;) {
    auto *node = from + at;
    auto nodeSize = readShort(node + 2);
    if ((nodeSize < kNodeSize) || (nodeSize > end - at) || (node[0] == kEnd)) {
      break;
    }
    if ((node[0] == kMedia) && (node[1] == kHardDrive) && (nodeSize >= kHardDriveSize) &&
        (node[kSignatureTypeOffset] == kSignatureGuid)) {
      memcpy(entry.loader.unique, node + kUniqueOffset, sizeof(entry.loader.unique));
      onPartition = true;
    } else if ((node[0] == kMedia) && (node[1] == kFilePath)) {
      // A path may be in several nodes, with or without a backslash where they meet.
      auto units = (nodeSize - kNodeSize) / 2;
      auto part = utf16Text(node + kNodeSize, terminated(node + kNodeSize, units));
      auto &path = entry.loader.path;
      if (!path.empty() && (path.back() != '\\') && !part.starts_with('\\')) {
        path += '\\';
      }
      path += part;
    }
    at += nodeSize;
  }
  entry.hasLoader = onPartition && !entry.loader.path.empty();
  return true;
}

std::vector<uint8_t> writeBootEntry(std::string_view description, const BootLoader &loader,
                                    uint32_t number, uint64_t first, uint64_t count) {
  std::vector<uint8_t> into(kHeaderSize);
  writeLittle(into.data(), kActive);
  if (!appendUtf16(description, into)) {
    return {};
  }
  into.insert(into.end(), 2, 0);

  auto path = into.size();
  into.resize(path + kHardDriveSize);
  auto *drive = into.data() + path;
  drive[0] = kMedia;
  drive[1] = kHardDrive;
  writeShort(drive + 2, kHardDriveSize);
  writeLittle(drive + kNumberOffset, number);
  writeLittle64(drive + kFirstOffset, first);
  writeLittle64(drive + kCountOffset, count);
  memcpy(drive + kUniqueOffset, loader.unique, sizeof(loader.unique));
  drive[kFormatOffset] = kFormatGpt;
  drive[kSignatureTypeOffset] = kSignatureGuid;

  auto file = into.size();
  into.resize(file + kNodeSize);
  if (!appendUtf16(loader.path, into)) {
    return {};
  }
  into.insert(into.end(), 2, 0);
  into[file] = kMedia;
  into[file + 1] = kFilePath;
  writeShort(into.data() + file + 2, into.size() - file);

  into.insert(into.end(), {kEnd, kEndEntire, kNodeSize, 0});
  writeShort(into.data() + 4, into.size() - path);
  return into;
}

bool sameLoader(const BootLoader &one, const BootLoader &other) {
  auto a = relative(one.path);
  auto b = relative(other.path);
  return !memcmp(one.unique, other.unique, sizeof(one.unique)) && (a.size() == b.size()) &&
         std::equal(a.begin(), a.end(), b.begin(),
                    [](char x, char y) { return lower(x) == lower(y); });
}

namespace {

SystemCallError readNumbers(BootVariables &variables, std::vector<uint16_t> &into) {
  std::vector<uint8_t> order;
  auto status = variables.readOrder(order);
  if (status == SystemCallError::kNotFound) {
    return SystemCallError::kSuccess;
  }
  if (status != SystemCallError::kSuccess) {
    return status;
  }
  for (size_t at = 0; at + 1 < order.size(); at += 2) {
    into.push_back(static_cast<uint16_t>(readShort(order.data() + at)));
  }
  return SystemCallError::kSuccess;
}
} // namespace

SystemCallError listBootEntries(BootVariables &variables, std::vector<NumberedEntry> &into) {
  std::vector<uint16_t> numbers;
  auto status = readNumbers(variables, numbers);
  if (status != SystemCallError::kSuccess) {
    return status;
  }
  for (auto number : numbers) {
    std::vector<uint8_t> bytes;
    NumberedEntry found{.number = number, .entry = {}};
    if ((variables.readEntry(number, bytes) == SystemCallError::kSuccess) &&
        readBootEntry(bytes.data(), bytes.size(), found.entry)) {
      into.push_back(std::move(found));
    }
  }
  return SystemCallError::kSuccess;
}

SystemCallError addBootEntry(BootVariables &variables, const NewBootEntry &wanted, uint16_t &number,
                             bool &added) {
  added = false;
  auto bytes = writeBootEntry(wanted.description, wanted.loader, wanted.partition, wanted.first,
                              wanted.count);
  if (bytes.empty()) {
    return SystemCallError::kInvalid;
  }

  std::vector<uint16_t> order;
  auto status = readNumbers(variables, order);
  if (status != SystemCallError::kSuccess) {
    return status;
  }
  std::vector<NumberedEntry> listed;
  status = listBootEntries(variables, listed);
  if (status != SystemCallError::kSuccess) {
    return status;
  }
  for (const auto &candidate : listed) {
    if (candidate.entry.hasLoader && sameLoader(candidate.entry.loader, wanted.loader)) {
      number = candidate.number;
      return SystemCallError::kSuccess;
    }
  }

  // The first number no entry has, or that of one for this loader that the order leaves out.
  auto reused = false;
  uint32_t at = 0;
  for (; at <= 0xffff; ++at) {
    std::vector<uint8_t> held;
    status = variables.readEntry(static_cast<uint16_t>(at), held);
    if (status == SystemCallError::kNotFound) {
      break;
    }
    if ((status != SystemCallError::kSuccess) && (status != SystemCallError::kBufferTooSmall)) {
      return status;
    }
    BootEntry entry;
    if ((status == SystemCallError::kSuccess) && readBootEntry(held.data(), held.size(), entry) &&
        entry.hasLoader && sameLoader(entry.loader, wanted.loader)) {
      reused = true;
      break;
    }
  }
  if (at > 0xffff) {
    return SystemCallError::kNoMemory;
  }
  number = static_cast<uint16_t>(at);
  status = variables.writeEntry(number, bytes);
  if (status != SystemCallError::kSuccess) {
    return status;
  }

  std::vector<uint8_t> tried(2 * (order.size() + 1));
  writeShort(tried.data(), number);
  auto *next = tried.data() + 2;
  for (auto other : order) {
    if (other != number) {
      writeShort(next, other);
      next += 2;
    }
  }
  tried.resize(static_cast<size_t>(next - tried.data()));
  status = variables.writeOrder(tried);
  if (status != SystemCallError::kSuccess) {
    if (!reused) {
      variables.writeEntry(number, {});
    }
    return status;
  }
  added = true;
  return SystemCallError::kSuccess;
}
} // namespace desktop::volumes

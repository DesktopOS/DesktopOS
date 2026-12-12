/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A flattened devicetree
 *   Desktop Machines Service
 **********************************************************/
#include "fdt.h"
#include <iterator>
#include <string.h>

namespace desktop::machines::monitor {
namespace {
constexpr uint32_t kMagic = 0xd00dfeed;
constexpr uint32_t kBeginNode = 1;
constexpr uint32_t kEndNode = 2;
constexpr uint32_t kProperty = 3;
constexpr uint32_t kEnd = 9;
constexpr uint32_t kHeaderSize = 40;
constexpr uint32_t kReservedSize = 16;

void putWord(uint8_t *at, uint32_t value) {
  at[0] = static_cast<uint8_t>(value >> 24);
  at[1] = static_cast<uint8_t>(value >> 16);
  at[2] = static_cast<uint8_t>(value >> 8);
  at[3] = static_cast<uint8_t>(value);
}
} // namespace

void DeviceTree::word(uint32_t value) {
  uint8_t bytes[4];
  putWord(bytes, value);
  structure_.insert(structure_.end(), bytes, bytes + 4);
}

void DeviceTree::pad() { structure_.resize((structure_.size() + 3) & ~size_t{3}); }

uint32_t DeviceTree::name(const char *value) {
  // The same name is stored once.
  auto length = strlen(value);
  for (size_t at = 0; at < strings_.size(); at += strlen(strings_.c_str() + at) + 1) {
    if (!strcmp(strings_.c_str() + at, value)) {
      return static_cast<uint32_t>(at);
    }
  }
  auto at = strings_.size();
  strings_.append(value, length + 1);
  return static_cast<uint32_t>(at);
}

void DeviceTree::begin(const char *name) {
  word(kBeginNode);
  structure_.insert(structure_.end(), name, name + strlen(name) + 1);
  pad();
}

void DeviceTree::end() { word(kEndNode); }

void DeviceTree::property(const char *name, const void *value, size_t size) {
  word(kProperty);
  word(static_cast<uint32_t>(size));
  word(this->name(name));
  auto *bytes = static_cast<const uint8_t *>(value);
  structure_.insert(structure_.end(), bytes, bytes + size);
  pad();
}

void DeviceTree::cells(const char *name, std::initializer_list<uint32_t> values) {
  std::vector<uint8_t> bytes(values.size() * 4);
  size_t at = 0;
  for (auto value : values) {
    putWord(bytes.data() + at, value);
    at += 4;
  }
  property(name, bytes.data(), bytes.size());
}

void DeviceTree::pairs(const char *name, std::initializer_list<uint64_t> values) {
  std::vector<uint8_t> bytes(values.size() * 8);
  size_t at = 0;
  for (auto value : values) {
    putWord(bytes.data() + at, static_cast<uint32_t>(value >> 32));
    putWord(bytes.data() + at + 4, static_cast<uint32_t>(value));
    at += 8;
  }
  property(name, bytes.data(), bytes.size());
}

void DeviceTree::strings(const char *name, std::initializer_list<const char *> values) {
  std::string joined;
  for (auto *value : values) {
    joined.append(value, strlen(value) + 1);
  }
  property(name, joined.data(), joined.size());
}

std::vector<uint8_t> DeviceTree::finish() {
  word(kEnd);
  auto structure = kHeaderSize + kReservedSize;
  auto strings = structure + static_cast<uint32_t>(structure_.size());
  auto total = strings + static_cast<uint32_t>(strings_.size());

  std::vector<uint8_t> blob(total);
  uint32_t header[] = {kMagic,
                       total,
                       structure,
                       strings,
                       kHeaderSize,
                       17,
                       16,
                       0,
                       static_cast<uint32_t>(strings_.size()),
                       static_cast<uint32_t>(structure_.size())};
  for (size_t i = 0; i < std::size(header); ++i) {
    putWord(blob.data() + i * 4, header[i]);
  }
  memcpy(blob.data() + structure, structure_.data(), structure_.size());
  memcpy(blob.data() + strings, strings_.data(), strings_.size());
  return blob;
}
} // namespace desktop::machines::monitor

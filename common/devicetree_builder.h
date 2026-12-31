/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Building a devicetree, for tests
 *   Desktop Common Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <cstring>
#include <desktop/devicetree.h>
#include <string>
#include <vector>

namespace desktop {
// Builds a flattened tree in the order its calls come.
class DevicetreeBuilder {
public:
  DevicetreeBuilder &begin(const char *name) {
    cell(kFdtBeginNode);
    bytes(name, strlen(name) + 1);
    return *this;
  }

  DevicetreeBuilder &end() {
    cell(kFdtEndNode);
    return *this;
  }

  DevicetreeBuilder &cells(const char *name, const std::vector<uint32_t> &values) {
    std::vector<uint32_t> encoded;
    for (auto value : values) {
      encoded.push_back(readBigEndian(value));
    }
    return property(name, encoded.data(), encoded.size() * sizeof(uint32_t));
  }

  // Several strings are one text with NULs between them.
  DevicetreeBuilder &text(const char *name, const std::string &value) {
    return property(name, value.c_str(), value.size() + 1);
  }

  DevicetreeBuilder &flag(const char *name) { return property(name, nullptr, 0); }

  const FdtHeader *finish() {
    cell(kFdtEnd);

    // The structure, then the strings, after the header.
    auto structureSize = static_cast<uint32_t>(structure_.size() * sizeof(uint32_t));
    FdtHeader header{};
    header.magic = readBigEndian(kFdtMagic);
    header.structureOffset = readBigEndian(sizeof(header));
    header.structureSize = readBigEndian(structureSize);
    header.stringsOffset = readBigEndian(sizeof(header) + structureSize);
    header.stringsSize = readBigEndian(static_cast<uint32_t>(strings_.size()));

    blob_.resize((sizeof(header) + structureSize + strings_.size()) / sizeof(uint32_t) + 1);
    header.totalSize = readBigEndian(static_cast<uint32_t>(blob_.size() * sizeof(uint32_t)));
    auto at = reinterpret_cast<uint8_t *>(blob_.data());
    memcpy(at, &header, sizeof(header));
    memcpy(at + sizeof(header), structure_.data(), structureSize);
    memcpy(at + sizeof(header) + structureSize, strings_.data(), strings_.size());
    return reinterpret_cast<const FdtHeader *>(blob_.data());
  }

private:
  void cell(uint32_t value) { structure_.push_back(readBigEndian(value)); }

  void bytes(const void *from, size_t size) {
    auto at = structure_.size();
    structure_.resize(at + (size + sizeof(uint32_t) - 1) / sizeof(uint32_t));
    if (size) {
      memcpy(&structure_[at], from, size);
    }
  }

  DevicetreeBuilder &property(const char *name, const void *value, size_t size) {
    cell(kFdtProperty);
    cell(static_cast<uint32_t>(size));
    cell(static_cast<uint32_t>(strings_.size()));
    strings_.append(name, strlen(name) + 1);
    bytes(value, size);
    return *this;
  }

  std::vector<uint32_t> structure_;
  std::string strings_;
  std::vector<uint32_t> blob_;
};
} // namespace desktop

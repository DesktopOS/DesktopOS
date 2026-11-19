/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reading numbers from bytes a file holds
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace desktop::media {

// Reads big-endian numbers from a span, as the containers store them. Reading past the end gives
// zeros and marks the reader failed, so a parser checks once, after reading a structure, rather
// than before each field.
class Bytes {
public:
  explicit Bytes(std::span<const uint8_t> bytes) : bytes_(bytes) {}

  uint8_t u8() { return take(1) ? bytes_[at_ - 1] : 0; }
  uint16_t u16() { return static_cast<uint16_t>(number(2)); }
  uint32_t u24() { return static_cast<uint32_t>(number(3)); }
  uint32_t u32() { return static_cast<uint32_t>(number(4)); }
  uint64_t u64() { return number(8); }
  int32_t s32() { return static_cast<int32_t>(u32()); }
  int64_t s64() { return static_cast<int64_t>(u64()); }

  // The next `size` bytes, or an empty span past the end.
  std::span<const uint8_t> bytes(size_t size) {
    if (!take(size)) {
      return {};
    }
    return bytes_.subspan(at_ - size, size);
  }
  void skip(size_t size) { (void)take(size); }

  size_t at() const { return at_; }
  size_t left() const { return bytes_.size() - at_; }
  bool failed() const { return failed_; }
  std::span<const uint8_t> rest() const { return bytes_.subspan(at_); }

private:
  bool take(size_t size) {
    if (failed_ || size > bytes_.size() - at_) {
      failed_ = true;
      return false;
    }
    at_ += size;
    return true;
  }
  uint64_t number(size_t size) {
    if (!take(size)) {
      return 0;
    }
    uint64_t value = 0;
    for (size_t index = at_ - size; index < at_; ++index) {
      value = (value << 8) | bytes_[index];
    }
    return value;
  }

  std::span<const uint8_t> bytes_;
  size_t at_ = 0;
  bool failed_ = false;
};

// A four-character code as a number, as boxes name themselves.
constexpr uint32_t fourcc(std::string_view name) {
  return (static_cast<uint32_t>(static_cast<uint8_t>(name[0])) << 24) |
         (static_cast<uint32_t>(static_cast<uint8_t>(name[1])) << 16) |
         (static_cast<uint32_t>(static_cast<uint8_t>(name[2])) << 8) |
         static_cast<uint32_t>(static_cast<uint8_t>(name[3]));
}
} // namespace desktop::media

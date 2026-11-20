// Chromium's BitReader: a buffer's bits read from its first byte's most significant one, with no
// emulation prevention bytes taken out.
#pragma once
#include <base/containers/span.h>
#include <cstdint>

namespace media {
class BitReader {
public:
  explicit BitReader(base::span<const uint8_t> data) : data_(data) {}
  BitReader(const BitReader &) = delete;
  BitReader &operator=(const BitReader &) = delete;

  template <typename T> [[nodiscard]] bool ReadBits(size_t count, T *out) {
    static_assert(sizeof(T) <= 8);
    uint64_t value;
    auto read = readBits(count, value);
    *out = static_cast<T>(value);
    return read;
  }
  [[nodiscard]] bool ReadBits(size_t count, bool *out) {
    uint64_t value = 0;
    auto read = count == 1 && readBits(1, value);
    *out = value != 0;
    return read;
  }
  [[nodiscard]] bool ReadFlag(bool *flag) { return ReadBits(1, flag); }
  [[nodiscard]] bool SkipBits(size_t count) {
    if (count > bits_available()) {
      read_ = data_.size() * 8;
      return false;
    }
    read_ += count;
    return true;
  }
  size_t bits_available() const { return data_.size() * 8 - read_; }
  size_t bits_read() const { return read_; }

private:
  bool readBits(size_t count, uint64_t &value) {
    value = 0;
    if (count > 64 || count > bits_available()) {
      read_ = data_.size() * 8;
      return false;
    }
    for (size_t bit = 0; bit < count; ++bit, ++read_) {
      value = (value << 1) | ((data_[read_ / 8] >> (7 - read_ % 8)) & 1);
    }
    return true;
  }

  base::span<const uint8_t> data_;
  size_t read_ = 0;
};
} // namespace media

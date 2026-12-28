/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SSH's wire format
 *   Desktop Key Agent
 **********************************************************/
#include "wire.h"

#include <algorithm>

namespace desktop::keys {
bool Reader::byte(uint8_t &value) {
  if (data_.empty()) {
    return false;
  }
  value = data_.front();
  data_ = data_.subspan(1);
  return true;
}

bool Reader::u32(uint32_t &value) {
  if (data_.size() < 4) {
    return false;
  }
  value = (uint32_t{data_[0]} << 24) | (uint32_t{data_[1]} << 16) | (uint32_t{data_[2]} << 8) |
          uint32_t{data_[3]};
  data_ = data_.subspan(4);
  return true;
}

bool Reader::string(std::span<const uint8_t> &value) {
  uint32_t size = 0;
  if (!u32(size) || (data_.size() < size)) {
    return false;
  }
  value = data_.first(size);
  data_ = data_.subspan(size);
  return true;
}

bool Reader::text(std::string_view &value) {
  std::span<const uint8_t> bytes;
  if (!string(bytes)) {
    return false;
  }
  value = std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  return true;
}

bool Reader::mpint(std::span<const uint8_t> &value) {
  if (!string(value) || (!value.empty() && (value.front() & 0x80))) {
    return false;
  }
  while (!value.empty() && (value.front() == 0)) {
    value = value.subspan(1);
  }
  return true;
}

bool Reader::boolean(bool &value) {
  uint8_t read = 0;
  if (!byte(read)) {
    return false;
  }
  value = (read != 0);
  return true;
}

void Writer::u32(uint32_t value) {
  for (auto shift : {24, 16, 8, 0}) {
    bytes.push_back(static_cast<uint8_t>(value >> shift));
  }
}

void Writer::string(std::span<const uint8_t> value) {
  u32(static_cast<uint32_t>(value.size()));
  bytes.insert(bytes.end(), value.begin(), value.end());
}

void Writer::text(std::string_view value) {
  string(std::span(reinterpret_cast<const uint8_t *>(value.data()), value.size()));
}

void Writer::mpint(std::span<const uint8_t> magnitude) {
  while (!magnitude.empty() && (magnitude.front() == 0)) {
    magnitude = magnitude.subspan(1);
  }
  // A set top bit would make it negative, so a zero goes first.
  auto padded = !magnitude.empty() && (magnitude.front() & 0x80);
  u32(static_cast<uint32_t>(magnitude.size() + (padded ? 1 : 0)));
  if (padded) {
    bytes.push_back(0);
  }
  bytes.insert(bytes.end(), magnitude.begin(), magnitude.end());
}

std::string base64(std::span<const uint8_t> data) {
  constexpr const char *kDigits =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string text;
  for (size_t at = 0; at < data.size(); at += 3) {
    uint32_t group = uint32_t{data[at]} << 16;
    auto count = std::min<size_t>(3, data.size() - at);
    if (count > 1) {
      group |= uint32_t{data[at + 1]} << 8;
    }
    if (count > 2) {
      group |= data[at + 2];
    }
    for (size_t digit = 0; digit < 4; ++digit) {
      text += (digit <= count) ? kDigits[(group >> (18 - 6 * digit)) & 63] : '=';
    }
  }
  return text;
}

bool fromBase64(std::string_view text, Bytes &into) {
  into.clear();
  while (text.ends_with('=')) {
    text.remove_suffix(1);
  }
  uint32_t group = 0;
  size_t bits = 0;
  for (auto character : text) {
    uint32_t value = 0;
    if ((character >= 'A') && (character <= 'Z')) {
      value = static_cast<uint32_t>(character - 'A');
    } else if ((character >= 'a') && (character <= 'z')) {
      value = static_cast<uint32_t>(character - 'a' + 26);
    } else if ((character >= '0') && (character <= '9')) {
      value = static_cast<uint32_t>(character - '0' + 52);
    } else if (character == '+') {
      value = 62;
    } else if (character == '/') {
      value = 63;
    } else {
      return false;
    }
    group = (group << 6) | value;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      into.push_back(static_cast<uint8_t>(group >> bits));
    }
  }
  // A lone digit holds too few bits for a byte, which no encoder writes.
  return bits < 6;
}
} // namespace desktop::keys

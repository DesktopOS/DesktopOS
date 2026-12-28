/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SSH's wire format
 *   Desktop Key Agent
 **********************************************************/
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The pieces SSH messages and keys are made of (RFC 4251 section 5), and the base64 that key files
// hold them in.
namespace desktop::keys {

using Bytes = std::vector<uint8_t>;

// Reads the SSH wire format's pieces from a buffer, each failing at the end of it.
class Reader {
public:
  explicit Reader(std::span<const uint8_t> data) : data_(data) {}

  bool byte(uint8_t &value);
  bool u32(uint32_t &value);
  bool string(std::span<const uint8_t> &value);
  bool text(std::string_view &value);

  // An mpint that must not be negative, as its magnitude: big-endian with no leading zero.
  bool mpint(std::span<const uint8_t> &value);

  bool boolean(bool &value);
  bool done() const { return data_.empty(); }

private:
  std::span<const uint8_t> data_;
};

// Writes the same pieces.
class Writer {
public:
  void byte(uint8_t value) { bytes.push_back(value); }
  void u32(uint32_t value);
  void string(std::span<const uint8_t> value);
  void text(std::string_view value);

  // A non-negative integer from its big-endian magnitude, leading zeros allowed.
  void mpint(std::span<const uint8_t> magnitude);

  Bytes bytes;
};

std::string base64(std::span<const uint8_t> data);

// Decodes base64 with or without its padding; false for anything else.
bool fromBase64(std::string_view text, Bytes &into);
} // namespace desktop::keys

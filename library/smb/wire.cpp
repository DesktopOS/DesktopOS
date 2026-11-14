/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SMB2 messages on the wire
 *   Desktop SMB Client
 **********************************************************/
#include <smb/wire.h>
#include <string.h>
#include <text/utf8.h>

namespace desktop::smb {

void Writer::u16(uint16_t value) {
  into_.push_back(static_cast<uint8_t>(value));
  into_.push_back(static_cast<uint8_t>(value >> 8));
}

void Writer::u32(uint32_t value) {
  for (int index = 0; index < 4; ++index) {
    into_.push_back(static_cast<uint8_t>(value >> (8 * index)));
  }
}

void Writer::u64(uint64_t value) {
  u32(static_cast<uint32_t>(value));
  u32(static_cast<uint32_t>(value >> 32));
}

bool Writer::utf16(std::string_view text) { return toUtf16(text, into_); }

void Writer::align(size_t boundary, size_t base) {
  while ((into_.size() - base) % boundary) {
    into_.push_back(0);
  }
}

void Writer::put16(size_t at, uint16_t value) { store16(into_.data() + at, value); }

void Writer::put32(size_t at, uint32_t value) { store32(into_.data() + at, value); }

std::span<const uint8_t> Reader::bytes(size_t count) {
  if (failed_ || (count > data_.size() - offset_)) {
    failed_ = true;
    return {};
  }
  auto taken = data_.subspan(offset_, count);
  offset_ += count;
  return taken;
}

uint8_t Reader::u8() {
  auto taken = bytes(1);
  return taken.empty() ? 0 : taken[0];
}

uint16_t Reader::u16() {
  auto taken = bytes(2);
  return taken.empty() ? 0 : load16(taken.data());
}

uint32_t Reader::u32() {
  auto taken = bytes(4);
  return taken.empty() ? 0 : load32(taken.data());
}

uint64_t Reader::u64() {
  auto taken = bytes(8);
  return taken.empty() ? 0 : load64(taken.data());
}

void Reader::seek(size_t offset) {
  if (offset > data_.size()) {
    failed_ = true;
    return;
  }
  offset_ = offset;
}

std::span<const uint8_t> Reader::at(size_t offset, size_t length) {
  if ((offset > data_.size()) || (length > data_.size() - offset)) {
    failed_ = true;
    return {};
  }
  return data_.subspan(offset, length);
}

std::string fromUtf16(std::span<const uint8_t> text) {
  std::string into;
  into.reserve(text.size() / 2);
  for (size_t at = 0; at + 1 < text.size(); at += 2) {
    char32_t unit = load16(text.data() + at);
    if ((unit >= 0xd800) && (unit < 0xdc00) && (at + 3 < text.size())) {
      char32_t low = load16(text.data() + at + 2);
      if ((low >= 0xdc00) && (low < 0xe000)) {
        text::append(into, 0x10000 + ((unit - 0xd800) << 10) + (low - 0xdc00));
        at += 2;
        continue;
      }
    }
    if ((unit >= 0xd800) && (unit < 0xe000)) {
      unit = text::kReplacement;
    }
    text::append(into, unit);
  }
  return into;
}

bool toUtf16(std::string_view text, Bytes &into) {
  if (!text::valid(text)) {
    return false;
  }
  for (size_t offset = 0; offset < text.size();) {
    auto character = text::next(text, offset);
    auto put = [&into](char32_t unit) {
      into.push_back(static_cast<uint8_t>(unit));
      into.push_back(static_cast<uint8_t>(unit >> 8));
    };
    if (character >= 0x10000) {
      character -= 0x10000;
      put(0xd800 + (character >> 10));
      put(0xdc00 + (character & 0x3ff));
    } else {
      put(character);
    }
  }
  return true;
}

void encode(const Header &header, Writer &into) {
  into.u32(kProtocolId);
  into.u16(kHeaderSize);
  into.u16(header.creditCharge);
  into.u32(header.status);
  into.u16(static_cast<uint16_t>(header.command));
  into.u16(header.credits);
  into.u32(header.flags);
  into.u32(header.nextCommand);
  into.u64(header.messageId);
  if (header.flags & kFlagAsync) {
    into.u64(header.asyncId);
  } else {
    into.u32(0);
    into.u32(header.treeId);
  }
  into.u64(header.sessionId);
  into.bytes(header.signature);
}

bool decode(std::span<const uint8_t> message, Header &into) {
  Reader reader(message);
  if ((reader.u32() != kProtocolId) || (reader.u16() != kHeaderSize)) {
    return false;
  }
  into.creditCharge = reader.u16();
  into.status = reader.u32();
  into.command = static_cast<Command>(reader.u16());
  into.credits = reader.u16();
  into.flags = reader.u32();
  into.nextCommand = reader.u32();
  into.messageId = reader.u64();
  if (into.flags & kFlagAsync) {
    into.asyncId = reader.u64();
    into.treeId = 0;
  } else {
    reader.skip(4);
    into.treeId = reader.u32();
    into.asyncId = 0;
  }
  into.sessionId = reader.u64();
  auto signature = reader.bytes(16);
  if (!reader.ok()) {
    return false;
  }
  memcpy(into.signature, signature.data(), sizeof(into.signature));
  return true;
}
} // namespace desktop::smb

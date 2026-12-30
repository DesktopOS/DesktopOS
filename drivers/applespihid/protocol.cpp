/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple's HID over SPI
 *   Desktop Drivers
 **********************************************************/
#include "protocol.h"

#include <algorithm>
#include <cstring>

namespace desktop::apple_spi_hid {
namespace {
// A packet's flags: sent by the device by itself, a request or its answer, or what the device sends
// when it is read with nothing to say.
constexpr uint8_t kReport = 0x20;
constexpr uint8_t kRequest = 0x40;
constexpr uint8_t kIdle = 0x80;

// Flags, device, then the offset of this part of the message, what is left after it and its length,
// 16 bits each. The checksum is the last two bytes.
constexpr size_t kPacketHeader = 8;
constexpr size_t kPacketData = kPacketSize - kPacketHeader - 2;

// Type, device, identifier, then the lengths of the answer and of the body. A checksum follows the
// body.
constexpr size_t kMessageHeader = 8;
constexpr size_t kChecksumSize = 2;

// The longest message taken, several times any the keyboard or touchpad sends.
constexpr size_t kLongestMessage = 4096;

uint16_t little16(std::span<const uint8_t> bytes, size_t at) {
  return static_cast<uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

uint32_t little32(std::span<const uint8_t> bytes, size_t at) {
  return little16(bytes, at) | (uint32_t{little16(bytes, at + 2)} << 16);
}

int32_t signed16(std::span<const uint8_t> bytes, size_t at) {
  return static_cast<int16_t>(little16(bytes, at));
}

void put16(std::span<uint8_t> bytes, size_t at, uint16_t value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
}
} // namespace

uint16_t checksum(std::span<const uint8_t> bytes) {
  constexpr uint16_t kReflected = 0xa001;
  uint16_t value = 0;
  for (auto byte : bytes) {
    value ^= byte;
    for (int bit = 0; bit < 8; ++bit) {
      value = static_cast<uint16_t>((value >> 1) ^ ((value & 1) ? kReflected : 0));
    }
  }
  return value;
}

Packet request(Device channel, uint8_t device, uint16_t type, uint8_t identifier,
               std::span<const uint8_t> body, uint16_t answerLength) {
  Packet packet{};
  auto length = std::min(body.size(), kPacketData - kMessageHeader - kChecksumSize);
  auto whole = kMessageHeader + length + kChecksumSize;

  packet[0] = kRequest;
  packet[1] = static_cast<uint8_t>(channel);
  put16(packet, 6, static_cast<uint16_t>(whole));

  auto message = std::span(packet).subspan(kPacketHeader, whole);
  put16(message, 0, type);
  message[2] = device;
  message[3] = identifier;
  put16(message, 4, answerLength);
  put16(message, 6, static_cast<uint16_t>(length));
  std::copy_n(body.begin(), length, message.begin() + kMessageHeader);
  put16(message, whole - kChecksumSize, checksum(message.first(whole - kChecksumSize)));

  put16(packet, kPacketSize - kChecksumSize,
        checksum(std::span(packet).first(kPacketSize - kChecksumSize)));
  return packet;
}

Assembler::Result Assembler::add(const Packet &packet, Message &message) {
  auto drop = [&](Result result) {
    gathered_.clear();
    expected_ = 0;
    return result;
  };

  if (std::all_of(packet.begin(), packet.end(), [](uint8_t byte) { return !byte; })) {
    return Result::kEmpty;
  }
  if (checksum(std::span(packet).first(kPacketSize - kChecksumSize)) !=
      little16(packet, kPacketSize - kChecksumSize)) {
    return drop(Result::kInvalid);
  }
  if (packet[0] == kIdle) {
    return Result::kEmpty;
  }

  auto offset = size_t{little16(packet, 2)};
  auto left = size_t{little16(packet, 4)};
  auto length = size_t{little16(packet, 6)};
  if (!length || (length > kPacketData)) {
    return drop(Result::kInvalid);
  }

  // A first part starts a message, whatever was under way.
  if (!offset) {
    drop(Result::kPartial);
    expected_ = length + left;
    flags_ = packet[0];
    channel_ = packet[1];
    if (expected_ > kLongestMessage) {
      return drop(Result::kInvalid);
    }
  } else if ((offset != gathered_.size()) || (offset + length + left != expected_) ||
             (packet[0] != flags_) || (packet[1] != channel_)) {
    return drop(Result::kInvalid);
  }

  gathered_.insert(gathered_.end(), packet.begin() + kPacketHeader,
                   packet.begin() + static_cast<ptrdiff_t>(kPacketHeader + length));
  if (left) {
    return Result::kPartial;
  }

  auto whole = std::span<const uint8_t>(gathered_);
  if (whole.size() < kMessageHeader + kChecksumSize) {
    return drop(Result::kInvalid);
  }
  auto body = size_t{little16(whole, 6)};
  auto end = kMessageHeader + body;
  if ((end + kChecksumSize > whole.size()) ||
      (checksum(whole.first(end)) != little16(whole, end))) {
    return drop(Result::kInvalid);
  }

  message.answer = flags_ != kReport;
  message.channel = channel_;
  message.type = little16(whole, 0);
  message.device = whole[2];
  message.identifier = whole[3];
  message.body.assign(whole.begin() + kMessageHeader, whole.begin() + static_cast<ptrdiff_t>(end));
  return drop(Result::kMessage);
}

// A report ID, then the size in hundredths of a millimeter and the range of each axis.
std::optional<Dimensions> readDimensions(std::span<const uint8_t> body) {
  constexpr size_t kLength = 17;
  constexpr uint32_t kMicrometers = 10;

  // Far larger than any touchpad, and small enough that the size in micrometers fits.
  constexpr uint32_t kLargest = 100000;
  if (body.size() < kLength) {
    return std::nullopt;
  }

  Dimensions read;
  auto width = little32(body, 1);
  auto height = little32(body, 5);
  read.left = signed16(body, 9);
  read.bottom = signed16(body, 11);
  read.right = signed16(body, 13);
  read.top = signed16(body, 15);
  if (!width || (width > kLargest) || !height || (height > kLargest) || (read.right <= read.left) ||
      (read.top <= read.bottom)) {
    return std::nullopt;
  }
  read.widthMicrometers = width * kMicrometers;
  read.heightMicrometers = height * kMicrometers;
  return read;
}

std::optional<TouchFrame> TouchReader::read(std::span<const uint8_t> body) {
  // The button, then the contacts, thirty bytes apart. In each, the position and how long the area
  // touched is, which is zero for a contact that has ended.
  constexpr size_t kButton = 31;
  constexpr size_t kFirstContact = 48;
  constexpr size_t kContactStride = 30;
  constexpr size_t kContactLength = 28;
  constexpr size_t kX = 2;
  constexpr size_t kY = 4;
  constexpr size_t kTouchLength = 16;
  if (body.size() < kFirstContact - 2) {
    return std::nullopt;
  }

  TouchFrame frame;
  frame.button = body[kButton] != 0;
  for (auto at = kFirstContact; at + kContactLength <= body.size(); at += kContactStride) {
    if (!little16(body, at + kTouchLength)) {
      continue;
    }
    frame.touches.push_back(
        {std::clamp(signed16(body, at + kX), dimensions_.left, dimensions_.right) -
             dimensions_.left,
         dimensions_.top - std::clamp(signed16(body, at + kY), dimensions_.bottom, dimensions_.top),
         0});
  }

  // Pairs the nearest first. A contact moves no further than this between two reports, a sixth of
  // the surface's width; what is further away is another finger.
  struct Pair {
    int64_t distance;
    size_t now;
    size_t before;
  };
  auto reach = int64_t{dimensions_.right - dimensions_.left} / 6;
  std::vector<Pair> pairs;
  for (size_t i = 0; i < frame.touches.size(); ++i) {
    for (size_t j = 0; j < last_.size(); ++j) {
      auto x = int64_t{frame.touches[i].x} - last_[j].x;
      auto y = int64_t{frame.touches[i].y} - last_[j].y;
      auto distance = x * x + y * y;
      if (distance <= reach * reach) {
        pairs.push_back({distance, i, j});
      }
    }
  }
  std::stable_sort(pairs.begin(), pairs.end(),
                   [](const Pair &a, const Pair &b) { return a.distance < b.distance; });

  std::vector<bool> named(frame.touches.size());
  std::vector<bool> kept(last_.size());
  for (const auto &pair : pairs) {
    if (!named[pair.now] && !kept[pair.before]) {
      frame.touches[pair.now].identifier = last_[pair.before].identifier;
      named[pair.now] = true;
      kept[pair.before] = true;
    }
  }
  for (size_t i = 0; i < frame.touches.size(); ++i) {
    if (!named[i]) {
      frame.touches[i].identifier = next_++;
    }
  }
  for (size_t j = 0; j < last_.size(); ++j) {
    if (!kept[j]) {
      frame.lifted.push_back(last_[j]);
    }
  }
  last_ = frame.touches;
  return frame;
}
} // namespace desktop::apple_spi_hid

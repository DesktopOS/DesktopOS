/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HCI packet reassembly
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace desktop::bluetooth {
// Reassembles HCI packets of one kind from the pieces a USB endpoint carries them in: an event
// can take several interrupt packets, and a bulk transfer can end partway through an ACL packet or
// hold the end of one and the start of the next. Its header gives each packet's length.
class Reassembler {
public:
  // An event's header: its code, then its parameters' length in one byte.
  static Reassembler events() { return Reassembler(2, 1, 1); }

  // An ACL packet's header: its handle and flags, then its length in two bytes.
  static Reassembler acl() { return Reassembler(4, 2, 2); }

  // Takes what a transfer brought, handing each whole packet to `deliver`.
  template <typename Deliver> void take(const uint8_t *bytes, size_t length, Deliver deliver) {
    held_.insert(held_.end(), bytes, bytes + length);
    size_t at = 0;
    while (held_.size() - at >= header_) {
      size_t body = held_[at + lengthAt_];
      if (lengthBytes_ == 2) {
        body |= size_t{held_[at + lengthAt_ + 1]} << 8;
      }
      if (held_.size() - at < header_ + body) {
        break;
      }
      deliver(held_.data() + at, header_ + body);
      at += header_ + body;
    }
    held_.erase(held_.begin(), held_.begin() + static_cast<long>(at));
  }

  void clear() { held_.clear(); }

private:
  Reassembler(size_t header, size_t lengthAt, size_t lengthBytes)
      : header_(header), lengthAt_(lengthAt), lengthBytes_(lengthBytes) {}

  size_t header_;
  size_t lengthAt_;
  size_t lengthBytes_;
  std::vector<uint8_t> held_;
};

// Reassembles voice packets, which cross an isochronous endpoint in pieces that may be lost: an HCI
// packet starts where a piece does or follows another, and its header names the voice link. After a
// loss, what comes is passed over until a piece starts with that header. For each packet that a
// loss took, one as long as the last is given, marked as holding no data, so that time is kept.
class VoiceReassembler {
public:
  // The handle of the link whose packets come.
  void follow(uint16_t handle) {
    held_.clear();
    handle_ = handle;
    length_ = 0;
    passing_ = false;
  }

  // Takes one piece, handing each whole packet to `deliver`.
  template <typename Deliver> void take(const uint8_t *bytes, size_t length, Deliver deliver) {
    held_.insert(held_.end(), bytes, bytes + length);
    size_t at = 0;
    while (held_.size() - at >= kHeader) {
      const auto *packet = held_.data() + at;
      if (((packet[0] | (packet[1] << 8)) & 0xcfff) != handle_ || !packet[2]) {
        at = held_.size();
        break;
      }
      passing_ = false;
      if (held_.size() - at < kHeader + packet[2]) {
        break;
      }
      length_ = packet[2];
      deliver(packet, kHeader + length_);
      at += kHeader + length_;
    }
    held_.erase(held_.begin(), held_.begin() + static_cast<long>(at));
    // The rest of a packet whose start was lost may be too short to be told from a header.
    if (passing_) {
      held_.clear();
    }
  }

  // A piece was lost.
  template <typename Deliver> void lost(Deliver deliver) {
    held_.clear();
    if (length_ && !std::exchange(passing_, true)) {
      std::vector<uint8_t> packet(kHeader + length_);
      packet[0] = static_cast<uint8_t>(handle_);
      packet[1] = static_cast<uint8_t>((handle_ >> 8) | (kNoData << 4));
      packet[2] = static_cast<uint8_t>(length_);
      deliver(packet.data(), packet.size());
    }
  }

private:
  static constexpr size_t kHeader = 3;

  // The packet status that says no data was received (Core 5.3, Vol 4, Part E, 5.4.3).
  static constexpr unsigned kNoData = 2;

  std::vector<uint8_t> held_;
  uint16_t handle_ = 0;
  size_t length_ = 0;
  // Whether a loss was, and no header has been seen since.
  bool passing_ = false;
};
} // namespace desktop::bluetooth

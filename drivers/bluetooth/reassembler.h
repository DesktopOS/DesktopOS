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
} // namespace desktop::bluetooth

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HCI connection counting
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>

namespace desktop::bluetooth {
// The controller's connections, followed from the events passing to the host stack, as Linux's
// hci_conn_count counts them for btusb: by handle, from the events that make one, Classic
// Connection Complete and the LE meta event's Connection Complete and both Enhanced Connection
// Completes, to the Disconnection Complete that ends it (Core 5.3, Vol 4, Part E, 7.7.3, 7.7.5,
// 7.7.65.1 and 7.7.65.10; 6.0 adds the second Enhanced). Each puts the status and the handle at the
// same place in its parameters, and only a successful one counts. A voice link is not among them,
// since it lasts no longer than the connection it belongs to, but its handle is kept.
class Links {
public:
  // Takes a whole event, its code, length and parameters. True if the count changed.
  bool take(const uint8_t *bytes, size_t length) {
    constexpr uint8_t kConnectionComplete = 0x03;
    constexpr uint8_t kDisconnectionComplete = 0x05;
    constexpr uint8_t kSynchronousConnectionComplete = 0x2c;
    constexpr uint8_t kLeMeta = 0x3e;
    constexpr uint8_t kLeConnectionComplete = 0x01;
    constexpr uint8_t kLeEnhancedConnectionComplete = 0x0a;
    constexpr uint8_t kLeEnhancedConnectionCompleteV2 = 0x29;

    if (length < 2) {
      return false;
    }
    const auto *parameters = bytes + 2;
    auto size = std::min<size_t>(bytes[1], length - 2);
    auto handleAt = [&](size_t at) {
      return static_cast<uint16_t>((parameters[at] | (parameters[at + 1] << 8)) & 0x0fff);
    };

    auto before = handles_.size();
    if ((bytes[0] == kConnectionComplete) && (size >= 3) && !parameters[0]) {
      handles_.insert(handleAt(1));
    } else if ((bytes[0] == kDisconnectionComplete) && (size >= 3) && !parameters[0]) {
      handles_.erase(handleAt(1));
      if (voice_ == handleAt(1)) {
        voice_.reset();
      }
    } else if ((bytes[0] == kSynchronousConnectionComplete) && (size >= 3) && !parameters[0]) {
      voice_ = handleAt(1);
    } else if ((bytes[0] == kLeMeta) && (size >= 4) && !parameters[1] &&
               ((parameters[0] == kLeConnectionComplete) ||
                (parameters[0] == kLeEnhancedConnectionComplete) ||
                (parameters[0] == kLeEnhancedConnectionCompleteV2))) {
      handles_.insert(handleAt(2));
    }
    return handles_.size() != before;
  }

  size_t size() const { return handles_.size(); }
  bool empty() const { return handles_.empty(); }

  // The handle of the voice link last made, while it lasts (Core 5.3, Vol 4, Part E, 7.7.35).
  std::optional<uint16_t> voice() const { return voice_; }

  // A reset of the controller ends every connection.
  void clear() {
    handles_.clear();
    voice_.reset();
  }

private:
  std::set<uint16_t> handles_;
  std::optional<uint16_t> voice_;
};
} // namespace desktop::bluetooth

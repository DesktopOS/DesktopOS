/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Readiness publishing
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <algorithm>
#include <base/readiness.h>
#include <base/system/event.h>
#include <stdint.h>
#include <vector>

// Separate from <base/readiness.h>, which the C library includes and which therefore cannot use the
// C++ standard library.
namespace desktop::base {

// The owner's side for a service with several watchers of one state, as a Stream service answers
// readinessEvent for each connection. Keeps one end per watcher and sets them all when the state
// changes. Single-threaded, like the executor it is used from.
class ReadinessPublisher {
public:
  explicit ReadinessPublisher(uint32_t bits = 0) : bits_(bits) {}

  ReadinessPublisher(const ReadinessPublisher &) = delete;
  ReadinessPublisher &operator=(const ReadinessPublisher &) = delete;

  ~ReadinessPublisher() {
    // Closing the kept ends is what sets kSignalPeerClosed on the watchers' ends.
    for (auto end : ends_) {
      (void)handleClose(end);
    }
  }

  // A new watched end carrying the current bits, owned by the caller and meant to be sent to it.
  // Invalid if one could not be made, which a Stream reply sends as no event, so the caller treats
  // the stream as always ready rather than waiting forever.
  EventHandle subscribe() {
    EventHandle kept;
    EventHandle given;
    if (eventCreate(&kept, &given) != SystemCallError::kSuccess) {
      return {};
    }

    EventHandle reduced;
    auto duplicated = handleDuplicate(given, HandleRights(kReadinessWatchRights), &reduced);
    (void)handleClose(given);
    if ((duplicated != SystemCallError::kSuccess) ||
        (bits_ && (eventSignalPeer(kept, 0, bits_) != SystemCallError::kSuccess))) {
      (void)handleClose(kept);
      if (duplicated == SystemCallError::kSuccess) {
        (void)handleClose(reduced);
      }
      return {};
    }

    ends_.push_back(kept);
    return reduced;
  }

  // Sets every watcher's bits to `bits`. Does nothing if they are unchanged, so callers can publish
  // after anything that might have changed the state. Ends whose watcher has gone are dropped here.
  void publish(uint32_t bits) {
    if (bits == bits_) {
      return;
    }

    bits_ = bits;
    std::erase_if(ends_, [bits](EventHandle end) {
      if (eventSignalPeer(end, kReadinessBits, bits) == SystemCallError::kSuccess) {
        return false;
      }

      (void)handleClose(end);
      return true;
    });
  }

  uint32_t bits() const { return bits_; }

private:
  uint32_t bits_;
  std::vector<EventHandle> ends_;
};
} // namespace desktop::base

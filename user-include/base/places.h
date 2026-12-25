/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Places in memory shared with a reader
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <cstdint>
#include <deque>
#include <optional>
#include <utility>

namespace desktop::base {

// Which of `kCount` places in memory hold items for a reader, and which one it is reading, for a
// writer that never waits: a reader that is late keeps the latest items and loses the oldest, and
// never the one it is reading. An Item has a `place`, which says where it is.
template <typename Item, uint32_t kCount> class Places {
  static_assert(kCount >= 2);

public:
  Places() {
    for (uint32_t place = 0; place < kCount; ++place) {
      free_.push_back(place);
    }
  }

  // Where the next item goes: a free place, or the oldest waiting one's.
  uint32_t place() {
    if (free_.empty()) {
      free_.push_back(waiting_.front().place);
      waiting_.pop_front();
    }
    return free_.front();
  }

  // The place place() answered holds `item`.
  void filled(Item item) {
    free_.pop_front();
    waiting_.push_back(std::move(item));
  }

  bool waiting() const { return !waiting_.empty(); }

  // Gives back the item taken last.
  void giveBack() {
    if (taken_) {
      free_.push_back(*std::exchange(taken_, {}));
    }
  }

  // The oldest item waiting, once waiting() says there is one.
  Item take() {
    auto item = std::move(waiting_.front());
    waiting_.pop_front();
    taken_ = item.place;
    return item;
  }

private:
  std::deque<uint32_t> free_;
  std::deque<Item> waiting_;
  std::optional<uint32_t> taken_;
};
} // namespace desktop::base

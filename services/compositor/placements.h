/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where carried windows were dropped
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <window/drag.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace desktop::compositor {

// Where drags that carried a window (Window.drag's `carries`) were released over nothing that took
// them, for a window of the dragging program to go: kept under a number that program is told
// (InputEvent.placement) and gives back to open a window there or move one (see
// services/windows.md, Carrying a window). Each is used once, only by the program whose drag left
// it, and only within window::kPlacementMicroseconds of the release.
//
// Pure policy, like Activations: times are microseconds on the monotonic clock, passed in by the
// caller, and programs are their Loader sessions. What a place means is the caller's.
template <typename Place> class Placements {
public:
  // At most this many are held; keeping another forgets the oldest.
  static constexpr size_t kMaximum = 16;

  // Keeps `place` for `session`'s program, released at `now`, and returns the number naming it,
  // never zero.
  uint32_t keep(uint64_t session, Place place, uint64_t now) {
    std::erase_if(kept_, [&](const Kept &kept) {
      return now - kept.released >= window::kPlacementMicroseconds;
    });
    if (kept_.size() >= kMaximum) {
      kept_.erase(kept_.begin());
    }
    if (++next_ == 0) {
      next_ = 1;
    }
    kept_.push_back({next_, session, now, std::move(place)});
    return next_;
  }

  // The place `number` names, if `session`'s program holds it and it was released less than
  // window::kPlacementMicroseconds before `now`. Asking uses it, whatever the answer.
  std::optional<Place> take(uint32_t number, uint64_t session, uint64_t now) {
    auto found = std::ranges::find_if(
        kept_, [&](const Kept &kept) { return kept.number == number && kept.session == session; });
    if (number == 0 || found == kept_.end()) {
      return std::nullopt;
    }
    auto fresh = now - found->released < window::kPlacementMicroseconds;
    auto place = std::move(found->place);
    kept_.erase(found);
    return fresh ? std::optional<Place>(std::move(place)) : std::nullopt;
  }

private:
  struct Kept {
    uint32_t number;
    uint64_t session;
    uint64_t released;
    Place place;
  };

  // In the order they were kept.
  std::vector<Kept> kept_;
  uint32_t next_ = 0;
};
} // namespace desktop::compositor

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where displays sit beside each other
 *   Desktop Compositor
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace desktop::compositor {

// Where outputs sit in the space they share: rectangles that do not overlap, each touching another
// along an edge, so the pointer crosses from one to the next there. Units are the caller's, the
// same for every rectangle. Arithmetic only, so it is tested on the build machine. See
// services/displays-proposal.md, Focus and the pointer.
namespace arrangement {

struct Spot {
  int64_t x = 0;
  int64_t y = 0;
  bool operator==(const Spot &) const = default;
};

// An output's size and where it is wanted, if anywhere.
struct Display {
  uint32_t width = 0;
  uint32_t height = 0;
  std::optional<Spot> wanted;
};

// How much of an edge two touching rectangles share at least, or the whole of the shorter edge
// where that is less: room for the pointer to cross.
inline constexpr int64_t kMinimumShared = 64;

namespace detail {
struct Box {
  int64_t x, y, width, height;
  int64_t right() const { return x + width; }
  int64_t bottom() const { return y + height; }
  bool overlaps(const Box &other) const {
    return x < other.right() && other.x < right() && y < other.bottom() && other.y < bottom();
  }
};

// `low` to `high`, or `low` where the range is empty.
inline int64_t clamp(int64_t value, int64_t low, int64_t high) {
  return std::max(low, std::min(value, high));
}

// Where a `width` by `height` rectangle wanted at `wanted` sits nearest it, touching one of
// `placed` along an edge and overlapping none: beside or above or below each placed one, slid along
// that edge toward where it was wanted, and within `snap` of lining up with that one's edges or
// middle, lined up. With nothing placed, where it was wanted.
inline Spot nearest(Spot wanted, uint32_t width, uint32_t height, std::span<const Box> placed,
                    int64_t snap) {
  if (placed.empty()) {
    return wanted;
  }
  auto w = static_cast<int64_t>(width);
  auto h = static_cast<int64_t>(height);
  std::optional<Spot> best;
  auto bestDistance = std::numeric_limits<int64_t>::max();
  auto consider = [&](Spot spot) {
    Box box{spot.x, spot.y, w, h};
    if (std::ranges::any_of(placed, [&box](const Box &other) { return box.overlaps(other); })) {
      return;
    }
    auto dx = spot.x - wanted.x;
    auto dy = spot.y - wanted.y;
    auto distance = dx * dx + dy * dy;
    if (distance < bestDistance) {
      bestDistance = distance;
      best = spot;
    }
  };
  // Along an edge `length` long from `start`, a side of `size` slid toward `toward`: sharing at
  // least kMinimumShared of it, and lined up with its ends or middle when within `snap`.
  auto along = [snap](int64_t toward, int64_t start, int64_t length, int64_t size) {
    auto shared = std::min({kMinimumShared, length, size});
    auto value = clamp(toward, start - size + shared, start + length - shared);
    for (auto lined : {start, start + length - size, start + (length - size) / 2}) {
      if (std::abs(value - lined) <= snap) {
        return lined;
      }
    }
    return value;
  };
  for (const auto &other : placed) {
    auto y = along(wanted.y, other.y, other.height, h);
    auto x = along(wanted.x, other.x, other.width, w);
    consider({other.right(), y});
    consider({other.x - w, y});
    consider({x, other.bottom()});
    consider({x, other.y - h});
  }
  if (best) {
    return *best;
  }
  // Every edge is taken: to the right of everything, level with the first.
  int64_t right = 0;
  for (const auto &other : placed) {
    right = std::max(right, other.right());
  }
  return {right, placed.front().y};
}
} // namespace detail

// Places `displays` in the order given: the first where it is wanted, and each after it where it is
// wanted if it touches one placed before it there without overlapping any, and otherwise at the
// nearest place that does (detail::nearest). One wanted nowhere goes to the right of those placed,
// its top level with the first's. Then all of them move together so the least x and the least y
// are zero. Returns each one's top left corner, in the order given.
inline std::vector<Spot> arrange(std::span<const Display> displays, int64_t snap = 0) {
  std::vector<detail::Box> placed;
  for (const auto &display : displays) {
    Spot wanted;
    if (display.wanted) {
      wanted = *display.wanted;
    } else if (!placed.empty()) {
      for (const auto &box : placed) {
        wanted.x = std::max(wanted.x, box.right());
      }
      wanted.y = placed.front().y;
    }
    auto at = detail::nearest(wanted, display.width, display.height, placed, snap);
    placed.push_back({at.x, at.y, display.width, display.height});
  }

  std::vector<Spot> spots;
  if (placed.empty()) {
    return spots;
  }
  auto left = std::ranges::min(placed, {}, &detail::Box::x).x;
  auto top = std::ranges::min(placed, {}, &detail::Box::y).y;
  for (const auto &box : placed) {
    spots.push_back({box.x - left, box.y - top});
  }
  return spots;
}
} // namespace arrangement
} // namespace desktop::compositor

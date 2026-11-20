// Chromium's Ranges: a sorted set of disjoint half-open ranges.
#pragma once
#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace media {
template <typename T> class Ranges {
public:
  // Adds [start, end), joining it with the ranges it overlaps or touches; answers how many there
  // are.
  size_t Add(T start, T end) {
    if (start == end) {
      return ranges_.size();
    }
    std::vector<std::pair<T, T>> merged;
    for (const auto &range : ranges_) {
      if (range.second < start || end < range.first) {
        merged.push_back(range);
      } else {
        start = std::min(start, range.first);
        end = std::max(end, range.second);
      }
    }
    merged.emplace_back(start, end);
    std::ranges::sort(merged);
    ranges_ = std::move(merged);
    return ranges_.size();
  }
  size_t size() const { return ranges_.size(); }
  T start(size_t index) const { return ranges_[index].first; }
  T end(size_t index) const { return ranges_[index].second; }
  void clear() { ranges_.clear(); }
  bool operator==(const Ranges &) const = default;
  // The ranges both this and `other` cover.
  Ranges IntersectionWith(const Ranges &other) const {
    Ranges both;
    for (const auto &mine : ranges_) {
      for (const auto &theirs : other.ranges_) {
        auto start = std::max(mine.first, theirs.first);
        auto end = std::min(mine.second, theirs.second);
        if (start < end) {
          both.Add(start, end);
        }
      }
    }
    return both;
  }
  // Whether [start, end) overlaps any range.
  bool Contains(T start, T end) const {
    return std::ranges::any_of(
        ranges_, [&](const auto &range) { return start < range.second && range.first < end; });
  }

private:
  std::vector<std::pair<T, T>> ranges_;
};
} // namespace media

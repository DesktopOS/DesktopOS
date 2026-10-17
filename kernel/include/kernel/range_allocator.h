/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Address range allocator
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace desktop::kernel {

// Sorted, non-overlapping spans within a bounded address range. Adjacent spans with
// equal payloads merge. Address spaces use these for reservations; reservations
// use them for backing spans. Lookup does not allocate; vector growth occurs on
// mutation. Units are bytes; placement takes an alignment, and callers keep sizes and
// requested addresses to whatever granularity they need.
template <typename Payload> class RangeAllocator {
public:
  struct Span {
    uintptr_t start;
    uintptr_t limit;
    Payload payload;
  };

  // Sets the bounds to allocate from, discarding all existing spans.
  void reset(uintptr_t start, uintptr_t limit) {
    spans_.clear();
    start_ = start;
    limit_ = limit;
  }

  auto begin() const { return spans_.begin(); }
  auto end() const { return spans_.end(); }
  bool empty() const { return spans_.empty(); }
  size_t size() const { return spans_.size(); }
  uintptr_t start() const { return start_; }
  uintptr_t limit() const { return limit_; }

  // Reserves room for `spans` spans while running out of memory is still harmless. A caller
  // rewriting several spans cannot restore the ones it replaced, so it reserves first and the
  // insertions that follow cannot allocate.
  void reserve(size_t spans) { spans_.reserve(spans); }

  // Replaces every span in a range with `replacements`, which must tile the range exactly and in
  // order. The new table is built alongside the live one and swapped in when complete, so a
  // throwing allocation or payload copy leaves the allocator unchanged.
  void replace(uintptr_t start, size_t size, const std::vector<Span> &replacements) {
    assert(size && (size <= limit_) && (start >= start_) && (start <= limit_ - size));

    auto limit = start + size;
    auto cursor = start;
    for (const auto &span : replacements) {
      assert((span.start == cursor) && (span.start < span.limit) && (span.limit <= limit));
      cursor = span.limit;
    }
    assert(cursor == limit);

    std::vector<Span> updated;
    updated.reserve(spans_.size() + replacements.size() + 2);

    auto append = [&](Span span) {
      if (!updated.empty() && (updated.back().limit == span.start) &&
          (updated.back().payload == span.payload)) {
        updated.back().limit = span.limit;
      } else {
        updated.push_back(std::move(span));
      }
    };

    for (const auto &span : spans_) {
      if (span.limit <= start) {
        append(span);
      } else if (span.start < start) {
        append(Span{span.start, start, span.payload});
      }
    }

    for (const auto &replacement : replacements) {
      append(replacement);
    }

    for (const auto &span : spans_) {
      if (span.start >= limit) {
        append(span);
      } else if (span.limit > limit) {
        append(Span{limit, span.limit, span.payload});
      }
    }

    spans_.swap(updated);
  }

  // Allocates the lowest free range that fits at a multiple of `alignment`, a power of two, or
  // returns zero if none does.
  //
  // Each candidate starts at least `gap` bytes after the preceding span, so running off the end of
  // one faults instead of reaching the next. The gap is part of choosing an address, not part of
  // the span, so allocateAt (where the caller chose the address) adds none.
  uintptr_t allocate(size_t size, size_t gap, size_t alignment, const Payload &payload) {
    auto address = findFree(size, gap, alignment);
    if (address) {
      insert(address, address + size, payload);
    }

    return address;
  }

  // The address allocate would choose, without allocating it.
  //
  // For callers whose payload depends on the address: a mapping records the pageset offset of
  // address zero, which depends on where it lands. The payload must be right before inserting,
  // since it decides whether the span merges with its neighbour.
  uintptr_t findFree(size_t size, size_t gap, size_t alignment) const {
    assert(alignment && !(alignment & (alignment - 1)));
    if (!size) {
      return 0;
    }

    // Whether [candidate, candidate + size) fits below `end`, where candidate is the first multiple
    // of the alignment at or after `cursor`. Arranged so nothing wraps, since the bounds can be
    // near the top of the address space.
    auto fits = [&](uintptr_t cursor, uintptr_t end, uintptr_t &candidate) {
      if (cursor >= end) {
        return false;
      }

      auto offset = (alignment - (cursor & (alignment - 1))) & (alignment - 1);
      if (offset >= end - cursor) {
        return false;
      }

      candidate = cursor + offset;
      return end - candidate >= size;
    };

    auto cursor = start_;
    uintptr_t candidate = 0;

    for (const auto &span : spans_) {
      if (fits(cursor, span.start, candidate)) {
        return candidate;
      }

      // A gap reaching past the end leaves no room after this span.
      if (gap > limit_ - span.limit) {
        return 0;
      }

      cursor = span.limit + gap;
    }

    return fits(cursor, limit_, candidate) ? candidate : 0;
  }

  // Allocates at the caller's address. Parts of the range already carrying an equal payload are
  // left unchanged (so re-allocating over an identical allocation is free), and anything else in
  // the way is refused.
  //
  // Nothing is written until the whole range is known to be acceptable, so a failed call changes
  // nothing.
  bool allocateAt(uintptr_t start, size_t size, const Payload &payload) {
    // Arranged so neither comparison can wrap for a request larger than the range.
    if (!size || (size > limit_) || (start < start_) || (start > limit_ - size)) {
      return false;
    }

    auto limit = start + size;
    std::vector<Span> holes;

    for (auto cursor = start; cursor < limit;) {
      auto span = find(cursor);
      if (!span) {
        // A hole extends to the next occupied address or the end of the request.
        auto next = following(cursor);
        auto end = std::min(limit, next ? next->start : limit);
        holes.push_back(Span{cursor, end, payload});
        cursor = end;
        continue;
      }

      if (!(span->payload == payload)) {
        return false;
      }

      cursor = span->limit;
    }

    // The holes were found before anything changed, and filling one cannot close another.
    for (const auto &hole : holes) {
      insert(hole.start, hole.limit, payload);
    }

    return true;
  }

  // The span covering the address, or null. Const and allocation-free, since the page fault handler
  // calls it.
  const Span *find(uintptr_t address) const {
    auto span = following(address);
    if (!span || (span->start > address)) {
      return nullptr;
    }

    return span;
  }

  // Frees the range, trimming and splitting spans it crosses. Parts already free are not an error.
  void release(uintptr_t start, size_t size) {
    if (!size) {
      return;
    }

    auto limit = start + size;

    for (size_t i = 0; i < spans_.size();) {
      auto &span = spans_[i];

      if ((span.limit <= start) || (span.start >= limit)) {
        ++i;
        continue;
      }

      if ((span.start >= start) && (span.limit <= limit)) {
        spans_.erase(spans_.begin() + i);
        continue;
      }

      if ((span.start < start) && (span.limit > limit)) {
        // The range is strictly inside the span, leaving two spans.
        auto tail = Span{limit, span.limit, span.payload};
        span.limit = start;
        spans_.insert(spans_.begin() + i + 1, tail);
        return;
      }

      if (span.start < start) {
        span.limit = start;
      } else {
        span.start = limit;
      }

      ++i;
    }
  }

  // The first span ending after the address: the only one that can contain it, otherwise the next
  // one. Null if there is none.
  const Span *following(uintptr_t address) const {
    auto position =
        std::lower_bound(spans_.begin(), spans_.end(), address,
                         [](const Span &span, uintptr_t value) { return span.limit <= value; });

    return (position == spans_.end()) ? nullptr : &*position;
  }

private:
  // Records a free range as allocated, merging with a neighbour that has the same payload.
  void insert(uintptr_t start, uintptr_t limit, const Payload &payload) {
    auto position =
        std::lower_bound(spans_.begin(), spans_.end(), start,
                         [](const Span &span, uintptr_t value) { return span.limit <= value; });

    position = spans_.insert(position, Span{start, limit, payload});
    auto index = static_cast<size_t>(position - spans_.begin());

    if ((index + 1 < spans_.size()) && (spans_[index].limit == spans_[index + 1].start) &&
        (spans_[index].payload == spans_[index + 1].payload)) {
      spans_[index].limit = spans_[index + 1].limit;
      spans_.erase(spans_.begin() + index + 1);
    }

    if (index && (spans_[index - 1].limit == spans_[index].start) &&
        (spans_[index - 1].payload == spans_[index].payload)) {
      spans_[index - 1].limit = spans_[index].limit;
      spans_.erase(spans_.begin() + index);
    }
  }

  std::vector<Span> spans_;
  uintptr_t start_ = 0;
  uintptr_t limit_ = 0;
};
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// What is occupied within one bounded range of addresses, and where there is room for more.
//
// Two of these describe a process's memory. The address space has one over its arena, whose spans
// are reservations; each reservation has one over itself, whose spans say what backs the addresses.
// The two differ only in what they carry, which is what Payload is for.
//
// The spans are held sorted and non-overlapping, with adjacent spans carrying equal payloads
// merged, so that allocating a page at a time does not grow the vector a page at a time. A vector
// rather than a map because find is called from the page fault handler, which may not allocate: a
// map's lookup would not, but every insertion into one would, and the two are not far enough apart
// to be worth the risk. Growth happens here only from a system call.
//
// Everything is in bytes and nothing is rounded. Callers align to whole pages before arriving.
template <typename Payload> class RangeAllocator {
public:
  struct Span {
    uintptr_t start;
    uintptr_t limit;
    Payload payload;
  };

  // The bounds this hands out from. Discards whatever was here, so it is a beginning rather than a
  // resize.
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

  // Room for a number of spans, taken while running out of memory still costs nothing. A caller
  // rewriting several spans at once has no way back to the ones it replaced, so it asks for the
  // room the rewrite could need before it begins and the insertions that follow cannot allocate.
  void reserve(size_t spans) { spans_.reserve(spans); }

  // Replaces every span in a range with `replacements`, which must tile the range exactly and in
  // order. The complete new table is built beside the live one and swapped in only once it is
  // finished, so an allocation or payload copy that throws leaves the allocator untouched.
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

  // The lowest free range that fits, or zero when nothing does.
  //
  // Each candidate begins `gap` bytes after whatever precedes it, so that running off the end of
  // one span faults instead of reaching the next. The guard is part of choosing an address and not
  // part of the span, so allocateAt -- where the caller chose the address -- has none.
  uintptr_t allocate(size_t size, size_t gap, const Payload &payload) {
    auto address = findFree(size, gap);
    if (address) {
      insert(address, address + size, payload);
    }

    return address;
  }

  // The address allocate would choose, without taking it.
  //
  // Two searches where one would do, for a caller whose payload is not known until the address is:
  // a mapping records where in a pageset its first page comes from, which is a different number
  // depending on where the mapping lands. Nothing may be inserted before that number is right,
  // because it is part of what decides whether this span joins the one beside it.
  uintptr_t findFree(size_t size, size_t gap) const {
    if (!size) {
      return 0;
    }

    auto cursor = start_;

    for (const auto &span : spans_) {
      if ((span.start > cursor) && (span.start - cursor >= size)) {
        return cursor;
      }

      cursor = span.limit + gap;
    }

    if ((cursor >= limit_) || (limit_ - cursor < size)) {
      return 0;
    }

    return cursor;
  }

  // The same at an address the caller chose. Parts of the range already carrying an equal payload
  // are left exactly as they are -- which is what makes allocating over memory that is already
  // allocated free of charge -- and anything else in the way is refused.
  //
  // Nothing is written until the whole range has been found acceptable, because a call that fails
  // has to leave the region as it was.
  bool allocateAt(uintptr_t start, size_t size, const Payload &payload) {
    // Arranged so that neither comparison can wrap, which a request larger than the whole range
    // would otherwise do.
    if (!size || (size > limit_) || (start < start_) || (start > limit_ - size)) {
      return false;
    }

    auto limit = start + size;
    std::vector<Span> holes;

    for (auto cursor = start; cursor < limit;) {
      auto span = find(cursor);
      if (!span) {
        // A hole runs to whatever occupies the next address, or to the end of the request.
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

    // The holes were found before anything moved, and filling one cannot close another.
    for (const auto &hole : holes) {
      insert(hole.start, hole.limit, payload);
    }

    return true;
  }

  // The span covering the address, or null. Allocation free and const: this is what the page fault
  // handler calls.
  const Span *find(uintptr_t address) const {
    auto span = following(address);
    if (!span || (span->start > address)) {
      return nullptr;
    }

    return span;
  }

  // Gives the range back, trimming and splitting whatever it runs through. A part of it that is
  // already free is not an error.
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
        // The range is strictly inside, so what is left is two spans rather than one.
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

private:
  // The first span that ends past the address, which is the only one that can contain it and
  // otherwise the one that follows it.
  const Span *following(uintptr_t address) const {
    auto position =
        std::lower_bound(spans_.begin(), spans_.end(), address,
                         [](const Span &span, uintptr_t value) { return span.limit <= value; });

    return (position == spans_.end()) ? nullptr : &*position;
  }

  // Records a range that is known to be free, joining it to a neighbour carrying the same payload
  // rather than leaving two spans that describe one thing.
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

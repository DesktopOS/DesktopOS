/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "desktopfs.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <stdint.h>
#include <utility>
#include <vector>

namespace desktop::filesystem::desktopfs {

// A list of pointers by index, as a tree's data or one level of its nodes lists them, held a run of
// kFanout at a time: the run one node of the level above covers. A run of holes need not be held,
// so a sparse file costs memory for what it stores and not for its length. See
// services/storage.md#block-lists-in-memory.
//
// Whether a run is held is the caller's to give a meaning: DesktopFormat lets go of a file's runs
// that match what its last commit published, and reads them back from that tree when needed.
//
// The list counts the pointers that are not holes, held or not (count()): set() and resize() keep
// the count as they change pointers, which they only do in runs that are held, and hold() and
// drop() leave it alone, since a run let go of reads back as it was. A list filled by hold() is
// given its count with setCount().
class Pointers {
public:
  // How many pointers the list covers, held or not.
  uint64_t size() const { return size_; }
  bool empty() const { return !size_; }

  // How many of them are not holes, held or not.
  uint64_t count() const { return count_; }
  void setCount(uint64_t count) { count_ = count; }

  // How many of those held are not holes: count() for a list every run of which is held.
  uint64_t heldCount() const {
    uint64_t total = 0;
    each([&total](uint64_t, const Pointer &) { ++total; });
    return total;
  }

  // The pointer at `index`, a hole past the end or where no run is held. A copy, const so that an
  // assignment to it does not compile: set() changes one.
  const Pointer operator[](uint64_t index) const {
    if (index >= size_) {
      return {};
    }

    auto run = runs_.find(runOf(index));
    if (run == runs_.end()) {
      return {};
    }

    auto at = static_cast<size_t>(index & (kFanout - 1));
    return (at < run->second.size()) ? run->second[at] : Pointer{};
  }

  // Sets the pointer at `index`, making the list long enough to cover it. A hole where no run is
  // held changes nothing else.
  void set(uint64_t index, const Pointer &pointer) {
    auto was = (*this)[index].block != 0;
    auto is = pointer.block != 0;
    count_ += is;
    count_ -= was;

    if (index >= size_) {
      size_ = index + 1;
    }

    auto run = runs_.find(runOf(index));
    if (run == runs_.end()) {
      if (!pointer.block) {
        return;
      }
      run = runs_.emplace(runOf(index), std::vector<Pointer>{}).first;
    }

    auto at = static_cast<size_t>(index & (kFanout - 1));
    if (at >= run->second.size()) {
      if (!pointer.block) {
        return;
      }
      run->second.resize(at + 1);
    }
    run->second[at] = pointer;
  }

  void append(const Pointer &pointer) { set(size_, pointer); }

  // Makes the list `size` long, dropping what is past a shorter end.
  void resize(uint64_t size) {
    if (size < size_) {
      each(size, size_, [this](uint64_t, const Pointer &) { --count_; });
      runs_.erase(runs_.lower_bound((size + kFanout - 1) >> kFanoutShift), runs_.end());
      if (auto at = static_cast<size_t>(size & (kFanout - 1)); at) {
        auto last = runs_.find(runOf(size));
        if ((last != runs_.end()) && (last->second.size() > at)) {
          last->second.resize(at);
        }
      }
    }
    size_ = size;
  }

  void clear() {
    runs_.clear();
    size_ = 0;
    count_ = 0;
  }

  // The first index at or after `from` whose pointer is not a hole, or size() if there is none.
  // Looked up afresh each time, so a loop that awaits between steps can go on whatever changed.
  uint64_t next(uint64_t from) const {
    for (auto run = runs_.lower_bound(runOf(from)); run != runs_.end(); ++run) {
      auto first = run->first << kFanoutShift;
      auto at = (from > first) ? static_cast<size_t>(from - first) : size_t{0};
      for (; at < run->second.size(); ++at) {
        if (first + at >= size_) {
          return size_;
        }
        if (run->second[at].block) {
          return first + at;
        }
      }
    }
    return size_;
  }

  // How many pointers from `index` on, no more than `limit`, read as one run: holes, or blocks one
  // after another under one key. At least one while `index` is in the list.
  uint64_t consecutive(uint64_t index, uint64_t limit) const {
    if (index >= size_) {
      return 0;
    }
    limit = std::min(limit, size_ - index);

    auto first = (*this)[index];
    if (!first.block) {
      return std::min(next(index), index + limit) - index;
    }

    uint64_t count = 1;
    for (auto run = runs_.find(runOf(index)); (run != runs_.end()) && (count < limit); ++run) {
      // A run not held, between this one and the last, is holes.
      auto start = run->first << kFanoutShift;
      if (start > index + count) {
        break;
      }

      const auto &pointers = run->second;
      for (auto at = static_cast<size_t>(index + count - start);
           (at < pointers.size()) && (count < limit); ++at, ++count) {
        if ((pointers[at].block != first.block + count) || (pointers[at].key != first.key)) {
          return count;
        }
      }

      // The rest of a run shorter than kFanout is holes.
      if (pointers.size() < kFanout) {
        break;
      }
    }
    return std::min(count, limit);
  }

  // Calls `visit(index, pointer)` for each pointer that is not a hole, in order of index. Nothing
  // may change the list meanwhile.
  template <typename Visit> void each(Visit &&visit) const {
    for (const auto &[run, pointers] : runs_) {
      auto first = run << kFanoutShift;
      for (size_t at = 0; at < pointers.size(); ++at) {
        if (pointers[at].block && (first + at < size_)) {
          visit(first + at, pointers[at]);
        }
      }
    }
  }

  // Like each(), for those in [from, to).
  template <typename Visit> void each(uint64_t from, uint64_t to, Visit &&visit) const {
    to = std::min(to, size_);
    for (auto run = runs_.lower_bound(runOf(from)); run != runs_.end(); ++run) {
      auto first = run->first << kFanoutShift;
      if (first >= to) {
        break;
      }
      for (size_t at = 0; at < run->second.size(); ++at) {
        auto index = first + at;
        if ((index >= from) && (index < to) && run->second[at].block) {
          visit(index, run->second[at]);
        }
      }
    }
  }

  // Runs, numbered as the nodes of the level above that cover them.
  static uint64_t runOf(uint64_t index) { return index >> kFanoutShift; }

  // Whether a run is held, and how many are.
  bool holds(uint64_t run) const { return runs_.contains(run); }
  size_t held() const { return runs_.size(); }

  // Holds a run as a node lists it, its kFanout pointers in order, replacing what was held.
  void hold(uint64_t run, std::vector<Pointer> pointers) {
    auto first = run << kFanoutShift;
    if (first >= size_) {
      return;
    }
    if (pointers.size() > size_ - first) {
      pointers.resize(static_cast<size_t>(size_ - first));
    }
    runs_[run] = std::move(pointers);
  }

  // Stops holding a run, whose pointers then read as holes.
  void drop(uint64_t run) { runs_.erase(run); }

  // Calls `visit(run)` for each run held, in order. Nothing may change the list meanwhile, but for
  // drop() of the run visited.
  template <typename Visit> void eachRun(Visit &&visit) {
    for (auto run = runs_.begin(); run != runs_.end();) {
      auto at = run->first;
      ++run;
      visit(at);
    }
  }

private:
  uint64_t size_ = 0;
  uint64_t count_ = 0;
  std::map<uint64_t, std::vector<Pointer>> runs_;
};

} // namespace desktop::filesystem::desktopfs

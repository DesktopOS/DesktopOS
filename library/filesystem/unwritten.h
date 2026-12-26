/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   How much a volume holds that it has not written
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstddef>
#include <stdint.h>
#include <utility>
#include <vector>

// What keeps programs from writing files faster than their volume takes them until memory is full:
// the runs of pages a volume let programs write, how many bytes of them it may hold, and how long a
// writer waits as it nears that. Free of the system, so the build machine tests it
// (unwritten_test.cpp). See services/files.md#holding-writers-back.
namespace desktop::filesystem {

// The runs of a file's pages that may be dirty, oldest first, counted in a total the file's volume
// keeps. No two overlap.
class GrantedRuns {
public:
  static constexpr uint64_t kPageSize = 4096;

  struct Run {
    uint64_t offset = 0;
    uint64_t length = 0;
  };

  explicit GrantedRuns(uint64_t &total) : total_(total) {}
  ~GrantedRuns() { clear(); }
  GrantedRuns(const GrantedRuns &) = delete;
  GrantedRuns &operator=(const GrantedRuns &) = delete;

  bool empty() const { return runs_.empty(); }
  uint64_t bytes() const { return bytes_; }
  auto begin() const { return runs_.begin(); }
  auto end() const { return runs_.end(); }

  // Adds a run, the newest. One going on from the last extends it, as a file written from start to
  // end does with every write: the runs are searched on every grant, so one for each write would
  // make writing a file quadratic in its number of writes.
  void add(Run run) {
    if (!run.length) {
      return;
    }
    if (!runs_.empty() && (runs_.back().offset + runs_.back().length == run.offset)) {
      runs_.back().length += run.length;
    } else {
      runs_.push_back(run);
    }
    count(run.length);
  }

  // Takes the oldest runs out, up to `most` bytes of them and what completes the last page,
  // splitting the last run.
  std::vector<Run> take(uint64_t most) {
    std::vector<Run> taken;
    size_t whole = 0;
    while (most && (whole < runs_.size())) {
      auto &run = runs_[whole];
      auto pages = most / kPageSize + ((most % kPageSize) ? 1 : 0);
      auto length = (run.length / kPageSize <= pages) ? run.length : pages * kPageSize;
      taken.push_back(Run{run.offset, length});
      most -= std::min(most, length);
      uncount(length);
      if (length < run.length) {
        run.offset += length;
        run.length -= length;
        break;
      }
      ++whole;
    }
    runs_.erase(runs_.begin(), runs_.begin() + static_cast<std::ptrdiff_t>(whole));
    return taken;
  }

  // Drops what lies in [from, to), keeping what is on either side.
  void drop(uint64_t from, uint64_t to) {
    std::vector<Run> kept;
    for (const auto &run : runs_) {
      auto after = run.offset + run.length;
      if (run.offset < from) {
        kept.push_back(Run{run.offset, std::min(after, from) - run.offset});
      }
      if (after > to) {
        auto start = std::max(run.offset, to);
        kept.push_back(Run{start, after - start});
      }
    }
    clear();
    for (const auto &run : kept) {
      count(run.length);
    }
    runs_ = std::move(kept);
  }

  void clear() {
    uncount(bytes_);
    runs_.clear();
  }

  // The parts of [offset, offset + length) no run covers, in order.
  std::vector<Run> missing(uint64_t offset, uint64_t length) const {
    std::vector<Run> covering;
    for (const auto &run : runs_) {
      if ((run.offset < offset + length) && (run.offset + run.length > offset)) {
        covering.push_back(run);
      }
    }
    std::sort(covering.begin(), covering.end(),
              [](const Run &left, const Run &right) { return left.offset < right.offset; });

    std::vector<Run> missing;
    auto at = offset;
    for (const auto &run : covering) {
      if (run.offset > at) {
        missing.push_back(Run{at, run.offset - at});
      }
      at = std::max(at, run.offset + run.length);
    }
    if (at < offset + length) {
      missing.push_back(Run{at, offset + length - at});
    }
    return missing;
  }

private:
  void count(uint64_t bytes) {
    bytes_ += bytes;
    total_ += bytes;
  }
  void uncount(uint64_t bytes) {
    bytes_ -= bytes;
    total_ -= bytes;
  }

  uint64_t &total_;
  uint64_t bytes_ = 0;
  std::vector<Run> runs_;
};

// How much may be held unwritten, in bytes, which follows how much memory could hold it.
struct UnwrittenLimits {
  static constexpr uint64_t kMegabyte = uint64_t{1} << 20;

  // The least a volume's limit is, however short memory is, and the most all volumes' is, however
  // much there is, so that what a crash loses and a sync() waits for stays bounded.
  static constexpr uint64_t kLeastVolume = 4 * kMegabyte;
  static constexpr uint64_t kMostEverywhere = 1024 * kMegabyte;
  static constexpr uint64_t kMostShare = 32 * kMegabyte;

  // A volume holding no more than this waits for nothing, whatever the limits.
  static constexpr uint64_t kAlways = kLeastVolume / 2;

  // What all volumes may hold together, and what one may.
  uint64_t everywhere = 2 * kLeastVolume;
  uint64_t volume = kLeastVolume;

  // `memory` is what could hold files: free memory and the file cache, dirty pages included. The
  // least there is at `critical` memory pressure, when what is held is what programs need back.
  static UnwrittenLimits of(uint64_t memory, bool critical) {
    UnwrittenLimits limits;
    if (critical) {
      return limits;
    }
    limits.everywhere = std::clamp(memory / 5, 2 * kLeastVolume, kMostEverywhere);
    limits.volume = limits.everywhere / 2;
    return limits;
  }

  // Where writing back starts, and what it then writes down to.
  uint64_t start() const { return volume / 2; }
  uint64_t target() const { return start() / 5 * 4; }

  // What a volume may hold whatever the others do. A slow volume holding all there may be then does
  // not stop a fast one, nor one whose writeback writes to a file on this one.
  uint64_t share() const { return std::clamp(volume / 4, kAlways, kMostShare); }

  // Whether a volume holding `held` takes no more until it has written some, with `dirty` held by
  // all volumes.
  bool full(uint64_t held, uint64_t dirty) const {
    return (held >= volume) || ((dirty >= everywhere) && (held >= share()));
  }

  // Whether it starts writing back, and how far down that goes.
  bool starts(uint64_t held, uint64_t dirty) const {
    return (held >= start()) || ((dirty >= everywhere / 2) && (held >= share()));
  }
  uint64_t goal(uint64_t dirty) const {
    return (dirty >= everywhere / 2) ? std::min(target(), share() / 2) : target();
  }
};

// Spreads writers out over the time their volume takes to write what they do, once it holds more
// than UnwrittenLimits::start(), so that they slow down to its speed rather than run to its limit
// and stop. As ZFS does it: a wait for each write, growing without bound toward the limit, and one
// clock for all writers of a volume, so many are held to what one would be. Halfway between the two
// a writer is given exactly the speed measured, so that is where a steady one settles.
class WritePace {
public:
  // The longest wait for one write, and the shortest worth a timer. A shorter one is owed.
  static constexpr uint64_t kLongest = 200000;
  static constexpr uint64_t kShortest = 1000;

  // The volume took `microseconds` to write `bytes`. A small write says little of the speed, being
  // mostly the wait for the device to answer, so each counts by its size.
  void wrote(uint64_t bytes, uint64_t microseconds) {
    auto speed =
        static_cast<double>(bytes) / static_cast<double>(std::max<uint64_t>(1, microseconds));
    auto weight = std::min(1.0, static_cast<double>(bytes) / UnwrittenLimits::kMegabyte);
    speed_ = speed_ ? speed_ + (speed - speed_) * weight : speed;
  }

  // How long a writer of `bytes` waits first, in microseconds, at the time `now`, with `held` bytes
  // unwritten. Nothing until a speed was measured.
  uint64_t wait(uint64_t now, uint64_t bytes, uint64_t held, const UnwrittenLimits &limits) {
    if (!speed_ || (held <= limits.start()) || (held >= limits.volume)) {
      return 0;
    }
    auto toward =
        static_cast<double>(held - limits.start()) / static_cast<double>(limits.volume - held);
    auto cost =
        std::min(static_cast<double>(bytes) / speed_ * toward, static_cast<double>(kLongest));
    next_ = std::min(std::max(next_, static_cast<double>(now)) + cost,
                     static_cast<double>(now + kLongest));
    auto wait = static_cast<uint64_t>(next_ - static_cast<double>(now));
    return (wait >= kShortest) ? wait : 0;
  }

private:
  // In bytes a microsecond.
  double speed_ = 0;

  // When the next writer goes, in microseconds, fractions kept so that small writes add up.
  double next_ = 0;
};
} // namespace desktop::filesystem

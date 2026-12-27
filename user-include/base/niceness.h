/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Unix niceness
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/process.h>
#include <stdint.h>

// Unix niceness over the scheduler's levels: what the C library's getpriority, setpriority and nice
// take and report, and what ps shows. See kernel/scheduling.md#niceness.
//
// There are five levels rather than forty values, and each is strictly above the ones below it
// rather than a weight, so a value means the level whose own value is nearest, ties going toward
// normal, and a level reports its own value: nice(1) changes nothing, and nice(10) makes a process
// run when nothing at normal can, and otherwise only enough not to starve.
namespace desktop::base {

struct NiceLevel {
  int nice;
  ProcessPriority level;
};

inline constexpr NiceLevel kNiceLevels[] = {
    {-20, ProcessPriority::kHigh}, {-10, ProcessPriority::kAboveNormal},
    {0, ProcessPriority::kNormal}, {10, ProcessPriority::kLow},
    {19, ProcessPriority::kIdle},
};

// The level a niceness means. Values past -20 and 19 mean those.
constexpr ProcessPriority levelOfNice(int nice) {
  nice = (nice < -20) ? -20 : ((nice > 19) ? 19 : nice);
  auto distance = [nice](const NiceLevel &entry) {
    return (entry.nice > nice) ? entry.nice - nice : nice - entry.nice;
  };
  auto magnitude = [](int value) { return (value < 0) ? -value : value; };

  const auto *nearest = &kNiceLevels[2];
  for (const auto &entry : kNiceLevels) {
    auto closer = distance(entry) < distance(*nearest);
    auto tied = (distance(entry) == distance(*nearest)) &&
                (magnitude(entry.nice) < magnitude(nearest->nice));
    if (closer || tied) {
      nearest = &entry;
    }
  }
  return nearest->level;
}

// The niceness a level reports, given as ProcessInfo and the process list give it, or false for a
// level no process can be given.
constexpr bool niceOfLevel(uint8_t level, int &nice) {
  for (const auto &entry : kNiceLevels) {
    if (static_cast<uint8_t>(entry.level) == level) {
      nice = entry.nice;
      return true;
    }
  }
  return false;
}

// The edges of the table in kernel/scheduling.md#niceness.
static_assert(levelOfNice(-16) == ProcessPriority::kHigh);
static_assert(levelOfNice(-15) == ProcessPriority::kAboveNormal);
static_assert(levelOfNice(-6) == ProcessPriority::kAboveNormal);
static_assert(levelOfNice(-5) == ProcessPriority::kNormal);
static_assert(levelOfNice(5) == ProcessPriority::kNormal);
static_assert(levelOfNice(6) == ProcessPriority::kLow);
static_assert(levelOfNice(14) == ProcessPriority::kLow);
static_assert(levelOfNice(15) == ProcessPriority::kIdle);
} // namespace desktop::base

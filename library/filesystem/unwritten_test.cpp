/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// What a volume holds unwritten, on the build machine: unwritten.h. That the volume follows it is
// checked by the suite's holdsWritersBack.
#include "unwritten.h"
#include <cstdio>

namespace {
using desktop::filesystem::GrantedRuns;
using desktop::filesystem::UnwrittenLimits;
using desktop::filesystem::WritePace;

int failures = 0;

void check(const char *name, bool passed) {
  if (!passed) {
    std::fprintf(stderr, "FAILED: %s\n", name);
    ++failures;
  }
}

constexpr auto kPageSize = GrantedRuns::kPageSize;

// A run in pages, as the runs wanted below are.
GrantedRuns::Run pages(uint64_t offset, uint64_t length) {
  return {offset * kPageSize, length * kPageSize};
}

bool same(const std::vector<GrantedRuns::Run> &runs,
          const std::vector<std::pair<uint64_t, uint64_t>> &wanted) {
  if (runs.size() != wanted.size()) {
    return false;
  }
  for (size_t at = 0; at < runs.size(); ++at) {
    auto run = pages(wanted[at].first, wanted[at].second);
    if ((runs[at].offset != run.offset) || (runs[at].length != run.length)) {
      return false;
    }
  }
  return true;
}

bool holds(const GrantedRuns &runs, const std::vector<std::pair<uint64_t, uint64_t>> &wanted) {
  return same({runs.begin(), runs.end()}, wanted);
}

void runs() {
  uint64_t total = 0;
  GrantedRuns one(total);
  {
    GrantedRuns other(total);
    one.add(pages(0, 10));
    one.add(pages(10, 10));
    one.add(pages(40, 10));
    other.add(pages(0, 5));
    check("runs that go on are one", holds(one, {{0, 20}, {40, 10}}));
    check("each file's bytes are counted in the volume's",
          (one.bytes() == 30 * kPageSize) && (total == 35 * kPageSize));
  }
  check("a file let go of leaves the volume's count", total == 30 * kPageSize);

  check("what is missing is the gaps",
        same(one.missing(5 * kPageSize, 50 * kPageSize), {{20, 20}, {50, 5}}));
  check("nothing is missing inside a run", one.missing(5 * kPageSize, 10 * kPageSize).empty());

  check("the oldest are taken first, and split",
        same(one.take(25 * kPageSize), {{0, 20}, {40, 5}}));
  check("the rest stays", holds(one, {{45, 5}}) && (total == 5 * kPageSize));
  check("a page is not split", same(one.take(kPageSize + 1), {{45, 2}}));
  check("nor the last one", same(one.take(2 * kPageSize + 1), {{47, 3}}) && !total);

  one.add(pages(47, 3));
  one.add(pages(60, 10));
  check("taking more than there is takes it all", same(one.take(UINT64_MAX), {{47, 3}, {60, 10}}));
  check("which leaves nothing", one.empty() && !total);

  one.add(pages(0, 100));
  one.drop(20 * kPageSize, 60 * kPageSize);
  check("dropping the middle keeps both sides",
        holds(one, {{0, 20}, {60, 40}}) && (total == 60 * kPageSize));
  one.drop(10 * kPageSize, UINT64_MAX);
  check("dropping the end keeps the start", holds(one, {{0, 10}}) && (total == 10 * kPageSize));
}

void limits() {
  constexpr auto kMegabyte = UnwrittenLimits::kMegabyte;
  for (auto memory : {uint64_t{0}, 16 * kMegabyte, 1500 * kMegabyte, 64 * 1024 * kMegabyte}) {
    auto limits = UnwrittenLimits::of(memory, false);
    check("writing back starts before the limit, and stops before it started",
          (limits.target() < limits.start()) && (limits.start() < limits.volume) &&
              (limits.volume < limits.everywhere));
    check("a volume's share lies under where it stops",
          (limits.share() <= limits.start()) && (limits.share() >= UnwrittenLimits::kAlways));
    check("a volume holding little never waits",
          !limits.full(UnwrittenLimits::kAlways - 1, UINT64_MAX) &&
              !limits.starts(UnwrittenLimits::kAlways - 1, UINT64_MAX));
    check("a volume at its limit waits", limits.full(limits.volume, 0));
    check("one held up by the others is writing back, to under its share",
          limits.starts(limits.share(), limits.everywhere) &&
              (limits.goal(limits.everywhere) < limits.share()));
    check("and waits only past its share", limits.full(limits.share(), limits.everywhere) &&
                                               !limits.full(limits.share() - 1, limits.everywhere));
  }

  auto limits = UnwrittenLimits::of(1500 * kMegabyte, false);
  check("a fifth of memory may be unwritten", limits.everywhere == 300 * kMegabyte);
  check("and no more than a gigabyte",
        UnwrittenLimits::of(uint64_t{64} << 30, false).everywhere == 1024 * kMegabyte);
  check("but the least when memory is critically short",
        UnwrittenLimits::of(uint64_t{64} << 30, true).volume == UnwrittenLimits::kLeastVolume);
}

// Runs a volume that takes `speed` bytes a microsecond against writers that would never stop, each
// writing `piece` bytes at a time, and returns what it held at the end.
uint64_t settles(uint64_t speed, uint64_t piece, size_t writers, const UnwrittenLimits &limits,
                 bool &overran) {
  WritePace pace;
  pace.wrote(speed * 1000, 1000);
  std::vector<uint64_t> ready(writers, 0);
  uint64_t held = limits.start();
  for (uint64_t now = 0; now < 20000000; now += 100) {
    held -= std::min(held, speed * 100);
    for (auto &at : ready) {
      // At most as many writes in a step as would fill memory at once.
      for (int burst = 0; (at <= now) && (burst < 64) && (held < limits.volume); ++burst) {
        held += piece;
        at = now + pace.wait(now, piece, held, limits);
      }
    }
    overran = overran || (held >= limits.volume + piece * writers);
  }
  return held;
}

void pace() {
  auto limits = UnwrittenLimits::of(uint64_t{4} << 30, false);
  WritePace fresh;
  check("nothing waits before a speed is measured",
        !fresh.wait(0, 1 << 20, limits.volume - 1, limits));
  fresh.wrote(100 << 20, 1000000);
  check("nor under where writing back starts", !fresh.wait(0, 1 << 20, limits.start(), limits));
  auto near = fresh.wait(0, 1 << 20, limits.volume - 1, limits);
  check("nor longer than the longest", near == WritePace::kLongest);

  // Small writes owe waits too short for a timer until they add up to one.
  WritePace small;
  small.wrote(100 << 20, 1000000);
  auto middle = (limits.start() + limits.volume) / 2;
  uint64_t waited = 0;
  for (int writes = 0; writes < 1024; ++writes) {
    waited = std::max(waited, small.wait(0, 4096, middle, limits));
  }
  check("small writes add up", (waited > 35000) && (waited < 45000));

  // One small write that waited for the device says little of its speed.
  auto expected = small.wait(1000000, 1 << 20, middle, limits);
  small.wrote(4096, 5000);
  auto after = small.wait(2000000, 1 << 20, middle, limits);
  check("a small write hardly changes the speed",
        (after >= expected) && (after < expected * 11 / 10));

  for (auto speed : {uint64_t{20}, uint64_t{500}, uint64_t{3000}}) {
    for (auto writers : {size_t{1}, size_t{8}}) {
      auto overran = false;
      auto held = settles(speed, 128 << 10, writers, limits, overran);
      check("writers settle between where writing back starts and the limit",
            !overran && (held > limits.start()) && (held < limits.volume));
    }
  }
}
} // namespace

int main() {
  runs();
  limits();
  pace();
  if (failures) {
    std::fprintf(stderr, "%d failed\n", failures);
    return 1;
  }
  std::puts("What a volume holds unwritten: ok");
  return 0;
}

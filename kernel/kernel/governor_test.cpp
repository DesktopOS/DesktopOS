/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Frequency choice test
 *   Desktop Kernel Core Component
 **********************************************************/
// kernel/include/kernel/governor.h and speed_cluster.h on the build machine, with the speeds of an
// M1 Pro's efficient cores and of some of its fast ones.
#include <kernel/governor.h>
#include <kernel/speed_cluster.h>

#include <cstdio>
#include <iterator>

namespace desktop::kernel {
namespace {
using governor::kSamplePeriod;
using governor::Window;

constexpr PerformanceState kEfficient[] = {
    {2064, 412, 5}, {1704, 288, 4}, {1332, 188, 3}, {972, 99, 2}, {600, 47, 1},
};
constexpr unsigned kEfficientCount = std::size(kEfficient);

// The first is one that only some of the processors reach at once.
constexpr PerformanceState kFast[] = {
    {3228, 4951, 15}, {3036, 4540, 12}, {2208, 2366, 8}, {1296, 865, 4}, {600, 290, 1},
};
constexpr unsigned kFastCount = std::size(kFast);
constexpr unsigned kSustained = 1;
constexpr unsigned kSlowest = kFastCount - 1;

int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

// What a processor that was busy for `percent` of a window at `frequency` is given next.
unsigned after(uint64_t percent, uint32_t frequency, unsigned limit = 0) {
  constexpr uint64_t kStart = 1000000;
  Window window;
  window.restart(kStart);
  window.begin(kStart);
  window.charge(kStart + kSamplePeriod * percent / 100, frequency);
  window.busySince = 0;
  return window.judge(kEfficient, kEfficientCount, limit, kStart + kSamplePeriod);
}

void windows() {
  check("always busy: the fastest", after(100, 600) == 0);
  check("always busy, held back: the fastest allowed", after(100, 600, 2) == 2);
  check("busy for 80%: the fastest", after(80, 600) == 0);
  check("hardly busy: the slowest", after(5, 2064) == kEfficientCount - 1);

  // 40% of 2064 MHz is 826 MHz of work, which 1032 MHz does in 80% of the time.
  check("busy for 40% at the fastest", after(40, 2064) == 2);

  // The same work at the state it was given keeps it there.
  check("busy for 62% of it", after(62, 1332) == 2);

  Window window;
  window.begin(5000000);
  check("an old window starts again", window.start == 5000000);
  check("nothing charged to an idle processor", Window{}.charge(1000, 600) == 0);
  check("a window of 4 ms is short", !window.worthJudging(5004000));
  check("one of 5 ms is not", window.worthJudging(5005000));
}

// A cluster of two of the fast processors, both idle, at the slowest state.
struct Pair {
  Pair() {
    cluster.setStates(kFast, kFastCount, kSustained, kSlowest);
    cluster.add(first, false, now);
    cluster.add(second, false, now);
  }

  // Goes where the processors want it, as the hardware would at once.
  unsigned follow(bool judged) {
    cluster.apply(cluster.next(judged, false, now), now);
    return cluster.applied();
  }

  // Keeps a processor busy for a period, with the look that ends it.
  unsigned work(ProcessorPerformance &member) {
    now += kSamplePeriod;
    return follow(cluster.look(member, now));
  }

  uint64_t now = 1000000;
  SpeedCluster cluster;
  ProcessorPerformance first;
  ProcessorPerformance second;
};

void interactive() {
  Pair pair;
  pair.cluster.run(pair.first, true, pair.now);
  check("an interactive thread is given a sustained state at once",
        pair.follow(false) == kSustained);

  pair.cluster.run(pair.second, false, pair.now);
  pair.now += 1000;
  check("its end is no window's", !pair.cluster.idle(pair.first, pair.now));
  check("the cluster stays as it is until one is judged", pair.follow(false) == kSustained);
}

void busy() {
  Pair pair;
  pair.cluster.run(pair.first, false, pair.now);
  check("a thread starts at the speed there is", pair.follow(false) == kSlowest);
  check("one that stays busy gets the fastest", pair.work(pair.first) == 0);
  check("its first period was at the slowest", pair.first.busyIn[kSlowest] == kSamplePeriod);

  // The other comes and goes, and wants little.
  pair.cluster.run(pair.second, false, pair.now);
  pair.now += 1000;
  pair.cluster.idle(pair.second, pair.now);
  check("a processor that wants less does not slow it", pair.follow(true) == 0);
  check("both are told its speed", (pair.first.reported == 0) && (pair.second.reported == 0));

  // The busy one stops. With nothing running, its speed is left alone.
  pair.now += 10000;
  check("going idle ends its window", pair.cluster.idle(pair.first, pair.now));
  check("an idle cluster stays as it is", pair.follow(true) == 0);

  // Left idle for long enough, it goes to the slowest.
  check("it is known to rest", pair.cluster.restingSince() == pair.now);
  pair.now += SpeedCluster::kRestPeriod - 1;
  check("not yet", pair.cluster.next(false, false, pair.now) == 0);
  check("an idle cluster rests at the slowest",
        pair.cluster.next(false, false, pair.now + 1) == kSlowest);
  check("but not with the preference for performance",
        pair.cluster.next(false, true, pair.now + 1) == 0);
  pair.now -= SpeedCluster::kRestPeriod - 1;

  // What is left is light work, and what the busy one wanted counts for a period more.
  pair.cluster.run(pair.second, false, pair.now);
  for (unsigned period = 0; period < 2; ++period) {
    pair.now += 1000;
    pair.cluster.idle(pair.second, pair.now);
    pair.now += kSamplePeriod - 1000;
    pair.cluster.run(pair.second, false, pair.now);
  }
  pair.now += 1000;
  pair.cluster.idle(pair.second, pair.now);
  pair.now += 5000;
  pair.cluster.run(pair.second, false, pair.now);
  check("light work slows it again", pair.follow(true) == kSlowest);
  pair.now += 1000;
  pair.cluster.idle(pair.second, pair.now);
  check("nothing slower to rest at", pair.cluster.restingSince() == 0);
}

void limits() {
  Pair pair;
  check("the preference for performance", pair.cluster.next(false, true, pair.now) == 0);

  SpeedCluster full;
  full.setStates(kFast, kFastCount, kSustained, 0);
  ProcessorPerformance members[SpeedCluster::kMaxMembers + 1];
  auto added = 0u;
  for (auto &member : members) {
    added += full.add(member, false, 0) ? 1 : 0;
  }
  check("no more processors than fit", added == SpeedCluster::kMaxMembers);
}
} // namespace
} // namespace desktop::kernel

int main() {
  desktop::kernel::windows();
  desktop::kernel::interactive();
  desktop::kernel::busy();
  desktop::kernel::limits();
  if (!desktop::kernel::failures) {
    std::printf("All frequency choices are as expected.\n");
  }
  return desktop::kernel::failures ? 1 : 0;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread placement self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include <atomic>
#include <cstdio>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/placement.h>
#include <kernel/process.h>
#include <kernel/processor.h>

#ifdef DBG
namespace desktop::kernel {

namespace {

void fail(const char *what, uint64_t found, uint64_t expected) {
  char message[160];
  snprintf(message, sizeof(message), "Placement: %s was %llu, expected %llu", what,
           static_cast<unsigned long long>(found), static_cast<unsigned long long>(expected));
  panic(message);
}

void expect(const char *what, uint64_t found, uint64_t expected) {
  if (found != expected) {
    fail(what, found, expected);
  }
}

void expectNear(const char *what, uint64_t found, uint64_t expected, uint64_t within) {
  if ((found + within < expected) || (found > expected + within)) {
    fail(what, found, expected);
  }
}

// The XPS 13 DX13260's processors: two performance cores, the second Intel's favored one, and four
// efficient ones.
constexpr CoreKind kXpsKinds[] = {CoreKind::kBig,    CoreKind::kBig,    CoreKind::kLittle,
                                  CoreKind::kLittle, CoreKind::kLittle, CoreKind::kLittle};
constexpr uint32_t kXpsCapacities[] = {50, 52, 34, 34, 34, 34};

void checkDecay() {
  expect("no time's decay", utilizationDecay(0), 65536);
  expect("a half life's decay", utilizationDecay(kUtilizationHalfLife), 32768);
  expect("two half lives' decay", utilizationDecay(2 * kUtilizationHalfLife), 16384);
  expect("32 half lives' decay", utilizationDecay(32 * kUtilizationHalfLife), 0);
  expectNear("half a half life's decay", utilizationDecay(kUtilizationHalfLife / 2), 46341, 1);
  expectNear("half a step's decay", utilizationDecay(kUtilizationHalfLife / 64), 64834, 2);

  uint32_t previous = 65536;
  for (uint64_t time = 0; time < 4 * kUtilizationHalfLife; time += 137) {
    auto decay = utilizationDecay(time);
    if (decay > previous) {
      fail("decay over time", decay, previous);
    }
    previous = decay;
  }

  // Running for a half life from nothing reaches half the share, a long run all of it, and a half
  // life idle halves what there was.
  expectNear("a half life's running",
             accumulateUtilization(0, 0, kUtilizationHalfLife, kFullUtilization),
             kFullUtilization / 2, 64);
  expectNear("a long run on a little processor",
             accumulateUtilization(0, 0, 40 * kUtilizationHalfLife, kFullUtilization / 2),
             kFullUtilization / 2, 64);
  expect("a half life idle",
         accumulateUtilization(kFullUtilization, kUtilizationHalfLife, 0, kFullUtilization),
         kFullUtilization / 2);
}

void checkTopology() {
  PlacementTopology xps;
  if (!buildPlacementTopology(kXpsKinds, kXpsCapacities, 6, xps)) {
    panic("Placement: the XPS 13's processors were not taken as hybrid");
  }
  expect("big processors", xps.big, 0x3);
  expect("little processors", xps.little, 0x3c);
  expect("the first big processor", xps.bigOrder[0], 1);
  expect("the second big processor", xps.bigOrder[1], 0);
  expect("the first little processor", xps.littleOrder[0], 2);
  expect("the favored core's share", xps.share[1], kFullUtilization);
  expect("a little processor's share", xps.share[2], uint64_t{kFullUtilization} * 34 / 52);
  expect("the busy threshold", xps.busyAbove, uint64_t{kFullUtilization} * 34 / 52 * 4 / 5);

  // Not hybrid: one kind, a kind unknown, a capacity unknown.
  PlacementTopology other;
  constexpr CoreKind kOneKind[] = {CoreKind::kBig, CoreKind::kBig};
  constexpr CoreKind kUnknown[] = {CoreKind::kBig, CoreKind::kUnknown};
  constexpr CoreKind kBoth[] = {CoreKind::kBig, CoreKind::kLittle};
  constexpr uint32_t kCapacities[] = {50, 34};
  constexpr uint32_t kNoCapacity[] = {50, 0};
  if (buildPlacementTopology(kOneKind, kCapacities, 2, other) ||
      buildPlacementTopology(kUnknown, kCapacities, 2, other) ||
      buildPlacementTopology(kBoth, kNoCapacity, 2, other)) {
    panic("Placement: a machine without both kinds known was taken as hybrid");
  }

  // Busy above four fifths of a little processor and until below three fifths.
  expect("busy above", busyUtilization(xps, false, xps.busyAbove + 1), true);
  expect("busy at", busyUtilization(xps, false, xps.busyAbove), false);
  expect("still busy between", busyUtilization(xps, true, xps.busyBelow), true);
  expect("no longer busy", busyUtilization(xps, true, xps.busyBelow - 1), false);

  // Every processor idle, from a little one and from a big one.
  expect("big from little", choosePlacement(xps, 0x3f, 2, Placement::kBig), 1);
  expect("normal from little", choosePlacement(xps, 0x3f, 2, Placement::kNormal), 2);
  expect("little from little", choosePlacement(xps, 0x3f, 2, Placement::kLittle), 2);
  expect("big from big", choosePlacement(xps, 0x3f, 0, Placement::kBig), 0);
  expect("normal from big", choosePlacement(xps, 0x3f, 0, Placement::kNormal), 2);
  expect("little from big", choosePlacement(xps, 0x3f, 0, Placement::kLittle), 2);

  // Only big processors idle: a little thread wakes none.
  expect("big with only big idle", choosePlacement(xps, 0x3, 3, Placement::kBig), 1);
  expect("normal with only big idle", choosePlacement(xps, 0x3, 3, Placement::kNormal), 1);
  expect("little with only big idle",
         static_cast<uint64_t>(choosePlacement(xps, 0x3, 3, Placement::kLittle) + 1), 0);

  // Only a little processor idle: anything takes it.
  expect("big with only little idle", choosePlacement(xps, 0x10, 0, Placement::kBig), 4);
  expect("little with only little idle", choosePlacement(xps, 0x10, 0, Placement::kLittle), 4);
  expect("nothing idle", static_cast<uint64_t>(choosePlacement(xps, 0, 0, Placement::kBig) + 1), 0);
}

// Where a thread ran under the made-up topology: turns of its loop, or wakes, on each kind.
struct Where {
  uint64_t bigMask = 0;
  std::atomic_bool stop{false};
  std::atomic_uint64_t onBig{0};
  std::atomic_uint64_t onLittle{0};

  void note() {
    if (bigMask & (uint64_t{1} << currentPcb()->number)) {
      onBig.fetch_add(1, std::memory_order_relaxed);
    } else {
      onLittle.fetch_add(1, std::memory_order_relaxed);
    }
  }
};

int spin(void *context) {
  auto *where = static_cast<Where *>(context);
  while (!where->stop.load(std::memory_order_relaxed)) {
    where->note();
  }
  return 0;
}

int wakeOften(void *context) {
  auto *where = static_cast<Where *>(context);
  while (!where->stop.load(std::memory_order_relaxed)) {
    sleep(2000, 0);
    where->note();
  }
  return 0;
}

ThreadRef startPlaced(ThreadFunction function, Where &where, Thread::Latency latency) {
  auto thread = Thread::create(function, &where);
  thread->setLatency(latency);
  thread->start();
  return thread;
}

void stopPlaced(const ThreadRef &thread, Where &where) {
  where.stop.store(true, std::memory_order_relaxed);
  if (!thread->wait(5000000)) {
    panic("Placement: a test thread never finished");
  }
}

// At least nine tenths of `where`'s turns or wakes on the kind expected.
void expectMostly(const char *what, uint64_t on, uint64_t off) {
  if (!on || (off * 9 > on)) {
    char message[160];
    snprintf(message, sizeof(message),
             "Placement: %s ran %llu times where it belongs and %llu elsewhere", what,
             static_cast<unsigned long long>(on), static_cast<unsigned long long>(off));
    panic(message);
  }
  DbgPrintf("Placement: %s ran %llu times where it belongs and %llu elsewhere", what,
            static_cast<unsigned long long>(on), static_cast<unsigned long long>(off));
}

// Places threads on this machine's processors as though the first half were big and the rest
// little, with the scheduler's own code, and checks where they ran.
void checkPlacing() {
  auto count = processorCount();
  if ((count < 2) || (count > kMaxPlacedProcessors)) {
    return;
  }

  CoreKind kinds[kMaxPlacedProcessors];
  uint32_t capacities[kMaxPlacedProcessors];
  for (unsigned i = 0; i < count; ++i) {
    auto big = i < count / 2;
    kinds[i] = big ? CoreKind::kBig : CoreKind::kLittle;
    capacities[i] = big ? 52 : 34;
  }
  static PlacementTopology madeUp;
  if (!buildPlacementTopology(kinds, capacities, count, madeUp)) {
    panic("Placement: the made-up topology was not taken as hybrid");
  }
  overridePlacement(&madeUp);

  // A background thread keeps to the little processors.
  {
    Where where;
    where.bigMask = madeUp.big;
    auto thread = startPlaced(spin, where, Thread::Latency::kBackground);
    sleep(100000);
    stopPlaced(thread, where);
    expectMostly("a background spinner", where.onLittle.load(), where.onBig.load());
  }

  // A normal thread starts on a little processor and moves to a big one once it keeps the little
  // one busy, which from nothing takes about 75 ms. Where no little processor is idle as it starts,
  // it starts on a big one instead (checkTopology's "normal with only big idle"), and, busy, stays;
  // the suite's other threads sometimes leave none idle, under emulation especially. Either way
  // it ends up on the big processors.
  {
    Where where;
    where.bigMask = madeUp.big;
    auto thread = startPlaced(spin, where, Thread::Latency::kNormal);
    sleep(150000);
    auto bigBefore = where.onBig.load();
    auto littleBefore = where.onLittle.load();
    sleep(150000);
    stopPlaced(thread, where);
    if (!littleBefore) {
      DbgPrintf("Placement: a normal spinner started on a big processor, no little one being idle");
    }
    expectMostly("a busy normal spinner, after its first 150 ms", where.onBig.load() - bigBefore,
                 where.onLittle.load() - littleBefore);
  }

  // While the processors favor efficiency, a busy normal thread stays on a little processor: a move
  // at about 85 ms, as above, would leave it more than half its turns on a big one. One that starts
  // on a big processor, because no little one was idle as it started, leaves at the big
  // processor's next look.
  {
    auto previous = setPlacementPreference(PerformancePreference::kEfficiency);
    Where where;
    where.bigMask = madeUp.big;
    auto thread = startPlaced(spin, where, Thread::Latency::kNormal);
    sleep(200000);
    stopPlaced(thread, where);
    setPlacementPreference(previous);
    expectMostly("a busy normal spinner favoring efficiency", where.onLittle.load(),
                 where.onBig.load());
  }

  // An interactive thread wakes on a big processor.
  {
    Where where;
    where.bigMask = madeUp.big;
    auto thread = startPlaced(wakeOften, where, Thread::Latency::kInteractive);
    sleep(100000);
    stopPlaced(thread, where);
    expectMostly("an interactive thread's wakes", where.onBig.load(), where.onLittle.load());
  }

  overridePlacement(nullptr);
}
} // namespace

void placementSelfTest() {
  checkDecay();
  checkTopology();
  checkPlacing();
}
} // namespace desktop::kernel
#endif

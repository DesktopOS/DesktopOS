/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB stream bookkeeping tests
 **********************************************************/
#include "stream.h"

#include <cassert>
#include <cstdio>

namespace {
using namespace desktop::xhci;

const StreamPacket kLost{0, true};

void testInOrder() {
  StreamSchedule schedule;
  schedule.queued(0, {0x10, 0x20, 0x30});
  schedule.queued(1, {0x40, 0x50, 0x60});

  assert(schedule.ended(0x10, {100, false}).empty());
  assert(schedule.ended(0x20, {0, false}).empty());
  auto finished = schedule.ended(0x30, {300, false});
  assert(finished.size() == 1 && finished[0].block == 0);
  assert(
      (finished[0].packets == std::vector<StreamPacket>{{100, false}, {0, false}, {300, false}}));
  assert(schedule.blocks() == 1);

  // Queued again behind what is left, at addresses the ring has come round to.
  schedule.queued(0, {0x10, 0x20, 0x30});
  assert(schedule.ended(0x40, {1, false}).empty());
  assert(schedule.ended(0x50, {1, false}).empty());
  assert(schedule.ended(0x60, {1, false}).size() == 1);
  assert(schedule.blocks() == 1);
}

void testMissed() {
  StreamSchedule schedule;
  schedule.queued(0, {0x10, 0x20});
  schedule.queued(1, {0x30, 0x40});
  schedule.queued(2, {0x50, 0x60});

  // One event past the end of two blocks ends both, whole or not.
  assert(schedule.ended(0x10, {7, false}).empty());
  auto finished = schedule.ended(0x50, {9, false});
  assert(finished.size() == 2);
  assert(finished[0].block == 0 && finished[1].block == 1);
  assert((finished[0].packets == std::vector<StreamPacket>{{7, false}, kLost}));
  assert((finished[1].packets == std::vector<StreamPacket>{kLost, kLost}));
  finished = schedule.ended(0x60, kLost);
  assert(finished.size() == 1 && finished[0].block == 2);
  assert((finished[0].packets == std::vector<StreamPacket>{{9, false}, kLost}));
  assert(schedule.blocks() == 0);
}

void testUnknown() {
  StreamSchedule schedule;
  assert(schedule.ended(0x10, {1, false}).empty());
  schedule.queued(0, {0x10, 0x20});
  assert(schedule.ended(0, kLost).empty());
  assert(schedule.ended(0x10, {1, false}).empty());

  // A second event for a transfer that is over changes nothing.
  assert(schedule.ended(0x10, {2, false}).empty());
  auto finished = schedule.ended(0x20, {3, false});
  assert((finished.at(0).packets == std::vector<StreamPacket>{{1, false}, {3, false}}));
}

void testBursts() {
  // High speed: up to three packets a microframe, which are the one burst's.
  auto bursts = isochronousBursts(3072, 1024, 2);
  assert(bursts.count == 0 && bursts.last == 2);
  bursts = isochronousBursts(1024, 1024, 0);
  assert(bursts.count == 0 && bursts.last == 0);

  // SuperSpeed: 48 KB is three bursts of sixteen, and 20 packets a burst of sixteen and one of
  // four.
  bursts = isochronousBursts(49152, 1024, 15);
  assert(bursts.count == 2 && bursts.last == 15);
  bursts = isochronousBursts(20 * 1024, 1024, 15);
  assert(bursts.count == 1 && bursts.last == 3);
}
} // namespace

int main() {
  testInOrder();
  testMissed();
  testUnknown();
  testBursts();
  printf("USB stream tests passed.\n");
  return 0;
}

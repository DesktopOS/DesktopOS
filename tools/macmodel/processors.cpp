/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: processor speed and idle
 *   Desktop Tools
 **********************************************************/
#include "processors.h"

#include "monitor.h"

extern "C" void loseFloatingPoint();

namespace desktop::macmodel {
namespace {
constexpr uint64_t kFirst = 0x210e20000;
constexpr uint64_t kStride = 0x1000000;
constexpr uint64_t kSize = 0x1000;
constexpr uint64_t kCommand = 0x20;
constexpr uint64_t kStatus = 0x50;

constexpr uint64_t kBusy = uint64_t{1} << 31;
constexpr uint64_t kSet = uint64_t{1} << 25;
constexpr uint64_t kLevel = 0x1f;

// Something else in the register, which is to be left as it is.
constexpr uint64_t kOther = uint64_t{1} << 20;

// The longest a change takes, as the tree has it.
constexpr uint64_t kChange = 56000;

// The efficient processors' cluster, then the fast ones' two: how many levels each has, the one it
// is at, which m1n1 leaves as it is here, the one it is changing from, and when that is done.
struct Cluster {
  uint64_t levels;
  uint64_t level;
  uint64_t previous;
  uint64_t changed;
};
constexpr unsigned kClusterCount = 3;
Cluster Clusters[kClusterCount] = {{5, 5, 5, 0}, {15, 7, 7, 0}, {15, 7, 7, 0}};
Lock ClusterLock;

Cluster &clusterAt(uint64_t address) { return Clusters[(address - kFirst) / kStride]; }

// What a wait does is in bits 25:24. Two stops the clock, and three turns the power off.
constexpr uint64_t kMode = uint64_t{3} << 24;
constexpr uint64_t kClockOff = uint64_t{2} << 24;
constexpr uint64_t kPowerOff = uint64_t{3} << 24;
constexpr uint64_t kMaxProcessors = 10;
bool WaitsWithoutPower[kMaxProcessors];
} // namespace

bool isCluster(uint64_t address) {
  return (address >= kFirst) && (address < kFirst + kClusterCount * kStride) &&
         ((address - kFirst) % kStride < kSize);
}

uint64_t readCluster(uint64_t address) {
  Region region(ClusterLock);
  const auto &cluster = clusterAt(address);
  auto changing = nanoseconds() < cluster.changed;
  switch ((address - kFirst) % kStride) {
  case kCommand:
    return kOther | cluster.level | (changing ? kBusy : 0);
  case kStatus:
    return (changing ? cluster.previous : cluster.level) << 4;
  default:
    fail("a register of a cluster's that is not modeled, at", address);
  }
}

void writeCluster(uint64_t address, uint64_t value) {
  Region region(ClusterLock);
  auto &cluster = clusterAt(address);
  if ((address - kFirst) % kStride != kCommand) {
    fail("a write to a register of a cluster's that takes none, at", address);
  }
  if (nanoseconds() < cluster.changed) {
    fail("a cluster asked to change speed while it does, at", address);
  }
  auto level = value & kLevel;
  if (((value & ~kLevel) != (kOther | kSet)) || !level || (level > cluster.levels)) {
    fail("a cluster asked for a speed it does not have,", value);
  }
  cluster.previous = cluster.level;
  cluster.level = level;
  cluster.changed = nanoseconds() + kChange;
}

uint64_t readWaitMode(uint64_t number) { return WaitsWithoutPower[number] ? kPowerOff : kClockOff; }

void writeWaitMode(uint64_t number, uint64_t value) {
  constexpr uint64_t kTrapWait = uint64_t{1} << 13;
  auto mode = value & kMode;
  if ((value & ~kMode) || ((mode != kClockOff) && (mode != kPowerOff))) {
    fail("a change to what a processor does while it waits,", value);
  }
  WaitsWithoutPower[number] = mode == kPowerOff;
  auto configuration = READ_REGISTER("hcr_el2") & ~kTrapWait;
  WRITE_REGISTER("hcr_el2", configuration | (WaitsWithoutPower[number] ? kTrapWait : 0));
}

void waitWithoutPower(uint64_t *registers) {
  constexpr uint64_t kMasked = 0xc0;
  if ((READ_REGISTER("spsr_el2") & kMasked) != kMasked) {
    fail("a processor without power with its interrupts on, at", READ_REGISTER("elr_el2"));
  }
  asm volatile("dsb sy\n"
               "wfi");
  for (unsigned index = 0; index < 31; ++index) {
    registers[index] = 0xdead0000dead0000 | index;
  }
  loseFloatingPoint();
}
} // namespace desktop::macmodel

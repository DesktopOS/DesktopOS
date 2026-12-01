/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread placement on hybrid processors
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <cstdio>
#include <kernel/commandline.h>
#include <kernel/kernel.h>
#include <kernel/placement.h>
#include <kernel/processor.h>

// See kernel/include/kernel/placement.h and kernel/scheduling.md#placement.
namespace desktop::kernel {

namespace {

// 2^(-i/32) for i from 0 to 32, where 65536 is one: the decay across each thirty-second of a half
// life, which is a millisecond.
constexpr uint32_t kDecay[33] = {
    65536, 64132, 62757, 61413, 60097, 58809, 57549, 56316, 55109, 53928, 52773,
    51642, 50535, 49452, 48393, 47356, 46341, 45348, 44376, 43425, 42495, 41584,
    40693, 39821, 38968, 38133, 37316, 36516, 35734, 34968, 34219, 33486, 32768,
};
constexpr uint64_t kDecayStep = kUtilizationHalfLife / 32;
constexpr uint32_t kOne = 65536;

// The machine's topology, which placement follows unless hybrid=0 (`Placed`), and the one it
// follows now: the machine's, a self-test's for a moment, or none.
PlacementTopology Machine;
const PlacementTopology *Placed = nullptr;
std::atomic<const PlacementTopology *> Active{nullptr};

// The processors' preference, as setPlacementPreference was last given it.
std::atomic<PerformancePreference> Preference{PerformancePreference::kBalancedPerformance};

// Fills `order` with the processors in `mask`, by capacity, largest first, then by number.
unsigned orderByCapacity(uint64_t mask, const uint32_t *capacities, uint8_t *order) {
  unsigned count = 0;
  for (; mask; mask &= mask - 1) {
    // Inserted after every processor of at least its capacity, so equals stay in number order.
    auto processor = static_cast<uint8_t>(__builtin_ctzll(mask));
    auto at = count++;
    for (; at && (capacities[order[at - 1]] < capacities[processor]); --at) {
      order[at] = order[at - 1];
    }
    order[at] = processor;
  }
  return count;
}

// The first processor of `order` in `idle`, `self` ahead of the rest, or -1.
int firstIdle(uint64_t idle, uint64_t kind, const uint8_t *order, unsigned count, unsigned self) {
  auto candidates = idle & kind;
  if (!candidates) {
    return -1;
  }
  if (candidates & (uint64_t{1} << self)) {
    return static_cast<int>(self);
  }
  for (unsigned i = 0; i < count; ++i) {
    if (candidates & (uint64_t{1} << order[i])) {
      return order[i];
    }
  }
  return -1;
}
} // namespace

bool buildPlacementTopology(const CoreKind *kinds, const uint32_t *capacities, unsigned count,
                            PlacementTopology &into) {
  if (!count || (count > kMaxPlacedProcessors)) {
    return false;
  }

  PlacementTopology topology;
  topology.count = count;
  uint32_t largest = 0;
  uint32_t largestLittle = 0;
  for (unsigned i = 0; i < count; ++i) {
    if (!capacities[i]) {
      return false;
    }
    switch (kinds[i]) {
    case CoreKind::kBig:
      topology.big |= uint64_t{1} << i;
      break;
    case CoreKind::kLittle:
      topology.little |= uint64_t{1} << i;
      largestLittle = std::max(largestLittle, capacities[i]);
      break;
    default:
      return false;
    }
    largest = std::max(largest, capacities[i]);
  }
  if (!topology.big || !topology.little) {
    return false;
  }

  topology.bigCount = orderByCapacity(topology.big, capacities, topology.bigOrder);
  topology.littleCount = orderByCapacity(topology.little, capacities, topology.littleOrder);
  for (unsigned i = 0; i < count; ++i) {
    topology.share[i] = static_cast<uint32_t>(uint64_t{kFullUtilization} * capacities[i] / largest);
  }

  auto littleShare = uint64_t{kFullUtilization} * largestLittle / largest;
  topology.busyAbove = static_cast<uint32_t>(littleShare * 4 / 5);
  topology.busyBelow = static_cast<uint32_t>(littleShare * 3 / 5);

  into = topology;
  return true;
}

uint32_t utilizationDecay(uint64_t microseconds) {
  auto halves = microseconds / kUtilizationHalfLife;
  if (halves >= 32) {
    return 0;
  }

  // Interpolated within a step: the curve is close enough to straight over a millisecond.
  auto within = microseconds % kUtilizationHalfLife;
  auto step = within / kDecayStep;
  auto part = within % kDecayStep;
  auto factor = kDecay[step] - (kDecay[step] - kDecay[step + 1]) * part / kDecayStep;
  return static_cast<uint32_t>(factor >> halves);
}

uint32_t accumulateUtilization(uint32_t utilization, uint64_t idle, uint64_t running,
                               uint32_t share) {
  uint64_t value = utilization;
  value = (value * utilizationDecay(idle)) >> 16;

  // What ran tends toward the share at the rate the rest decays: across `running`, the old value
  // keeps `kept` of itself and the share fills the rest.
  auto kept = utilizationDecay(running);
  value = ((value * kept) + (uint64_t{share} * (kOne - kept))) >> 16;
  return static_cast<uint32_t>(value);
}

bool busyUtilization(const PlacementTopology &topology, bool wasBusy, uint32_t utilization) {
  return wasBusy ? (utilization >= topology.busyBelow) : (utilization > topology.busyAbove);
}

int choosePlacement(const PlacementTopology &topology, uint64_t idle, unsigned self,
                    Placement wanted) {
  auto big = [&] {
    return firstIdle(idle, topology.big, topology.bigOrder, topology.bigCount, self);
  };
  auto little = [&] {
    return firstIdle(idle, topology.little, topology.littleOrder, topology.littleCount, self);
  };

  switch (wanted) {
  case Placement::kBig: {
    auto chosen = big();
    return (chosen >= 0) ? chosen : little();
  }
  case Placement::kNormal: {
    auto chosen = little();
    return (chosen >= 0) ? chosen : big();
  }
  case Placement::kLittle:
    return little();
  default:
    return -1;
  }
}

const PlacementTopology *placementTopology() { return Active.load(std::memory_order_acquire); }

PerformancePreference setPlacementPreference(PerformancePreference preference) {
  return Preference.exchange(preference, std::memory_order_relaxed);
}

bool placementMovesBusy() {
  return Preference.load(std::memory_order_relaxed) != PerformancePreference::kEfficiency;
}

void initializePlacement() {
  auto count = processorCount();
  if (count > kMaxPlacedProcessors) {
    return;
  }

  CoreKind kinds[kMaxPlacedProcessors];
  uint32_t capacities[kMaxPlacedProcessors];
  for (unsigned i = 0; i < count; ++i) {
    kinds[i] = pcb(static_cast<int>(i))->placement.kind;
    capacities[i] = pcb(static_cast<int>(i))->placement.capacity;
  }
  if (!buildPlacementTopology(kinds, capacities, count, Machine)) {
    // Said only where a processor gave its kind, which none does on a machine with one kind.
    auto kindsGiven =
        std::any_of(kinds, kinds + count, [](CoreKind kind) { return kind != CoreKind::kUnknown; });
    for (unsigned i = 0; kindsGiven && (i < count); ++i) {
      if ((kinds[i] == CoreKind::kUnknown) || !capacities[i]) {
        printf("Placement: threads are placed without regard to the processors' kinds: processor "
               "%u's %s is unknown.\n",
               i, (kinds[i] == CoreKind::kUnknown) ? "kind" : "capacity");
        break;
      }
    }
    return;
  }

  // Each processor as its kind and capacity: "P50", "E34".
  char described[kMaxPlacedProcessors * 6] = {};
  size_t used = 0;
  for (unsigned i = 0; (i < count) && (used < sizeof(described)); ++i) {
    used += static_cast<size_t>(snprintf(described + used, sizeof(described) - used, "%s%c%u",
                                         i ? " " : "", (kinds[i] == CoreKind::kBig) ? 'P' : 'E',
                                         capacities[i]));
  }

  if (!commandLineNumber("hybrid", 1)) {
    printf("Placement: hybrid=0 places threads without regard to the processors' kinds (%s).\n",
           described);
    return;
  }

  Placed = &Machine;
  Active.store(Placed, std::memory_order_release);
  printf("Placement: threads are placed by class across processors %s.\n", described);
}

uint64_t placementTimer(uint64_t now) {
  auto &self = *currentPcb();
  auto due = self.placement.lookAt.load(std::memory_order_relaxed);
  if (!due) {
    return kNoDeadline;
  }
  if (now < due) {
    return due;
  }

  // The scheduler makes the look, with its lock, which this level cannot take.
  self.placement.lookAt.store(0, std::memory_order_relaxed);
  self.placement.lookNow.store(true, std::memory_order_relaxed);
  invokeScheduler(static_cast<int>(self.number));
  return kNoDeadline;
}

#ifdef DBG
void overridePlacement(const PlacementTopology *topology) {
  Active.store(topology ? topology : Placed, std::memory_order_release);
}
#endif
} // namespace desktop::kernel

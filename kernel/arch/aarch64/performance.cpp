/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Performance states
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/performance.h>
#include <array>
#include <atomic>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/performance.h>
#include <kernel/processor.h>
#include <kernel/speed_cluster.h>
#include <memory>
#include <vector>

// Chooses the frequency of each cluster of an Apple chip's processors from how busy they have been.
// See kernel/performance.md#clusters.
namespace desktop::kernel {
namespace {
// A cluster's registers, each of 64 bits: one that asks for a state by its level, and one that says
// which the cluster runs at. Nothing here chooses a voltage, which the chip has for each level.
constexpr size_t kCommand = 0x20 / sizeof(uint64_t);
constexpr uint64_t kCommandBusy = uint64_t{1} << 31;
constexpr uint64_t kCommandSet = uint64_t{1} << 25;
constexpr uint64_t kCommandLevel = 0x1f;
#ifdef DBG
constexpr size_t kStatus = 0x50 / sizeof(uint64_t);
constexpr uint64_t levelIn(uint64_t status) { return (status >> 4) & 0xf; }
#endif

// How soon to ask again of a cluster still changing to the state it was last asked for. The longest
// the devicetree gives a change is 56 microseconds.
constexpr uint64_t kRetry = 60;

std::atomic<PerformancePreference> Preference{PerformancePreference::kBalancedPerformance};
} // namespace

struct ClusterGovernor {
  // Taken by the scheduler, the timer and an IPI.
  Spinlock lock{"performance cluster", Irql::kIpi};
  SpeedCluster speeds;
  volatile uint64_t *registers = nullptr;

  // When a processor of another cluster may slow this one down, since nothing runs here that could,
  // or zero.
  std::atomic<uint64_t> restsAt{0};

  // Has the cluster run at the state its processors call for. False if it is still changing to
  // another and has to be asked again. Called with the lock.
  bool follow(bool judged, uint64_t now) {
    auto fastest =
        Preference.load(std::memory_order_relaxed) == PerformancePreference::kPerformance;
    auto followed = change(speeds.next(judged, fastest, now), now);
    auto since = fastest ? 0 : speeds.restingSince();
    restsAt.store(since ? since + SpeedCluster::kRestPeriod : 0, std::memory_order_relaxed);
    return followed;
  }

private:
  bool change(unsigned state, uint64_t now) {
    if (state == speeds.applied()) {
      return true;
    }
    auto command = registers[kCommand];
    if (command & kCommandBusy) {
      return false;
    }
    registers[kCommand] = (command & ~kCommandLevel) | kCommandSet | speeds.state(state).control;
    speeds.apply(state, now);
    return true;
  }
};

namespace {
std::vector<std::unique_ptr<ClusterGovernor>> *Clusters;

// Puts this processor in its cluster, of those `context` lists by the processors' numbers. At IPI
// level, so that the processor's own governor is never partway through an update.
void join(void *context) {
  auto &pcb = *currentPcb();
  auto *cluster = static_cast<ClusterGovernor *const *>(context)[pcb.number];
  if (!cluster) {
    return;
  }

  Spinlock::Region region(cluster->lock);
  auto busy = pcb.currentThread != pcb.idleThread.get();
  auto now = getMonotonicTicks();
  if (cluster->speeds.add(pcb.performance, busy, now)) {
    pcb.performance.cluster = cluster;
  }
}

// A cluster's governor, or null if what the devicetree says of it cannot be used.
std::unique_ptr<ClusterGovernor> makeCluster(const SpeedDescription &description) {
  auto usable = description.count && (description.count <= kMaxPerformanceStates);
  for (unsigned index = 0; usable && (index < description.count); ++index) {
    const auto &state = description.states[index];
    usable = state.control && (state.control <= kCommandLevel) && state.frequency &&
             (!index || (state.frequency < description.states[index - 1].frequency));
  }
  if (!usable) {
    DbgPrintf("Processor speeds at %lx are left alone: their table is not as expected",
              description.registers.start);
    return nullptr;
  }

  auto cluster = std::make_unique<ClusterGovernor>();
  cluster->registers = static_cast<volatile uint64_t *>(
      mapIoSpace(description.registers.start, description.registers.size,
                 MemoryPermissions::kReadWrite, MemoryCache::kStrongUncacheable));

  // The state firmware left it in. One the table does not have is taken for the slowest, and the
  // first processor to be judged asks for another.
  auto level = cluster->registers[kCommand] & kCommandLevel;
  auto states = description.states;
  auto applied = static_cast<unsigned>(
      std::find_if(states, states + description.count,
                   [&](const PerformanceState &state) { return state.control == level; }) -
      states);
  cluster->speeds.setStates(states, description.count, description.sustained,
                            std::min(applied, description.count - 1));
  return cluster;
}

// The descriptions of every processor, by the kernel's number for it. Null for one there is none
// of.
using Described = std::array<const boot::ProcessorDescription *, boot::kMaxProcessors>;

Described describe(const boot::ProcessorDescription *processors, size_t count) {
  Described described{};
  for (size_t number = 0; number < processorCount(); ++number) {
    auto affinity = pcb(static_cast<int>(number))->apicId;
    auto found = std::find_if(processors, processors + count,
                              [&](const auto &each) { return each.affinity == affinity; });
    described[number] = (found == processors + count) ? nullptr : found;
  }
  return described;
}

// Gives each processor its kind and capacity, where some do more per cycle than others. Those that
// do the most are the big ones. A capacity is what the processor does at its fastest against the
// one that does the most, of 1024.
void setKinds(const Described &described, const SpeedDescription *speeds, size_t speedCount) {
  uint64_t rates[boot::kMaxProcessors] = {};
  uint64_t highestRate = 0;
  uint32_t most = 0;
  auto least = UINT32_MAX;
  for (size_t number = 0; number < processorCount(); ++number) {
    if (auto *processor = described[number]) {
      most = std::max(most, processor->workPerCycle);
      least = std::min(least, processor->workPerCycle);
      auto own = std::find_if(speeds, speeds + speedCount, [&](const auto &each) {
        return each.identifier == processor->speeds;
      });
      if (own != speeds + speedCount) {
        rates[number] = uint64_t{processor->workPerCycle} * own->states[0].frequency;
        highestRate = std::max(highestRate, rates[number]);
      }
    }
  }
  if ((least >= most) || !highestRate) {
    return;
  }

  for (size_t number = 0; number < processorCount(); ++number) {
    if (auto *processor = described[number]) {
      auto &placement = pcb(static_cast<int>(number))->placement;
      placement.kind = (processor->workPerCycle == most) ? CoreKind::kBig : CoreKind::kLittle;
      placement.capacity = static_cast<uint32_t>(rates[number] * 1024 / highestRate);
    }
  }
}
} // namespace

void initializePerformance(const boot::ProcessorDescription *processors, size_t count,
                           const SpeedDescription *speeds, size_t speedCount) {
  auto described = describe(processors, count);
  setKinds(described, speeds, speedCount);

  // pstates=0 leaves the clusters at the speed firmware had them at.
  Clusters = new std::vector<std::unique_ptr<ClusterGovernor>>;
  ClusterGovernor *clusters[boot::kMaxProcessors] = {};
  for (size_t index = 0; commandLineNumber("pstates", 1) && (index < speedCount); ++index) {
    auto cluster = makeCluster(speeds[index]);
    if (!cluster) {
      continue;
    }
    for (size_t number = 0; number < processorCount(); ++number) {
      if (described[number] && (described[number]->speeds == speeds[index].identifier)) {
        clusters[number] = cluster.get();
      }
    }
    const auto &made = cluster->speeds;
    DbgPrintf("Processor speeds: %u from %u to %u MHz, at %u", made.count(),
              made.state(made.count() - 1).frequency, made.state(0).frequency,
              made.state(made.applied()).frequency);
    Clusters->push_back(std::move(cluster));
  }
  if (!Clusters->empty()) {
    ipiCall(join, clusters);
  }
}

// The states come from the devicetree, and no program has others to give.
SystemCallError setPerformanceStates(unsigned, uint32_t, const PerformanceState *, size_t,
                                     uint32_t) {
  return SystemCallError::kNoCall;
}

void performanceSwitch(bool toIdle, bool interactive, uint64_t now) {
  // Raised before finding the processor, so a thread changing its own class is not moved to another
  // one partway through.
  InterruptProtection::Region protection(Irql::kTimer);
  auto &performance = currentPcb()->performance;
  auto *cluster = performance.cluster;
  if (!cluster) {
    return;
  }

  auto asked = true;
  {
    Spinlock::Region region(cluster->lock);
    auto judged = false;
    if (toIdle) {
      judged = cluster->speeds.idle(performance, now);
    } else {
      cluster->speeds.run(performance, interactive, now);
    }
    asked = cluster->follow(judged, now);
  }

  // An idle processor sleeps through what would have been its next look. Another asks for what it
  // wanted of the cluster, if that is still so.
  if (toIdle) {
    if (performance.due) {
      withdrawPreemption(performance.due);
      performance.due = 0;
    }
    for (const auto &other : *Clusters) {
      auto restsAt = other->restsAt.load(std::memory_order_relaxed);
      if (restsAt && (now >= restsAt)) {
        Spinlock::Region region(other->lock);
        other->follow(false, now);
      }
    }
    return;
  }

  auto due = asked ? now + governor::kSamplePeriod : now + kRetry;
  if (!performance.due || (due < performance.due)) {
    performance.due = due;
    requestPreemption(due);
  }
}

uint64_t performanceTimer(uint64_t now) {
  auto &performance = currentPcb()->performance;
  auto *cluster = performance.cluster;
  if (!cluster || !performance.due) {
    return kNoDeadline;
  }
  if (now < performance.due) {
    return performance.due;
  }

  Spinlock::Region region(cluster->lock);
  auto judged = cluster->speeds.look(performance, now);
  performance.due = cluster->follow(judged, now)
                        ? performance.window.start + governor::kSamplePeriod
                        : now + kRetry;
  return performance.due;
}

SystemCallError setPerformancePreference(PerformancePreference preference) {
  if (static_cast<uint32_t>(preference) >
      static_cast<uint32_t>(PerformancePreference::kEfficiency)) {
    return SystemCallError::kInvalid;
  }
  if (Clusters->empty()) {
    return SystemCallError::kNoCall;
  }
  Preference.store(preference, std::memory_order_relaxed);

  // A cluster that is still changing follows at one of its processors' next switch or look.
  for (const auto &cluster : *Clusters) {
    Spinlock::Region region(cluster->lock);
    cluster->follow(true, getMonotonicTicks());
  }
  return SystemCallError::kSuccess;
}

SystemCallError readPerformanceLevels(SystemPerformanceLevels *, size_t, size_t &) {
  return SystemCallError::kNoCall;
}

uint32_t referenceCycleMegahertz() { return 0; }

#ifdef DBG
// Keeps this processor busy until its windows have been judged, and then says what each cluster was
// asked for and runs at. The chip may hold the fastest states back, so the two can differ.
void performanceSelfTest() {
  InterruptProtection::Region protection(Irql::kDispatch);
  const auto &performance = currentPcb()->performance;
  if (!performance.cluster) {
    return;
  }

  stall(3 * governor::kSamplePeriod);
  if (performance.current || performance.cluster->speeds.applied()) {
    panic("A processor kept busy does not run at its fastest state");
  }
  for (const auto &cluster : *Clusters) {
    Spinlock::Region region(cluster->lock);
    const auto &speeds = cluster->speeds;
    DbgPrintf("Processor speeds: level %lu was asked for, and %lu is in force",
              static_cast<unsigned long>(speeds.state(speeds.applied()).control),
              static_cast<unsigned long>(levelIn(cluster->registers[kStatus])));
  }
}
#endif
} // namespace desktop::kernel

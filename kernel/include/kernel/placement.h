/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread placement on hybrid processors
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>

// Which processor a waking thread is given on a machine with two kinds of core, such as Intel's
// performance and efficient cores. See kernel/scheduling.md#placement.
namespace desktop::kernel {

// A processor's kind, as the architecture finds it: big (Intel's performance cores) or little (its
// efficient cores), or kUnknown where the processor does not say.
enum class CoreKind : uint8_t { kUnknown, kBig, kLittle };

// Where a thread is placed, from its latency class, its level and how busy it keeps a processor:
// an interactive thread, or a normal one that keeps a little processor busy unless the processors
// favor efficiency, wakes a big processor first (kBig); a background or below-normal thread wakes
// only a little one (kLittle); anything else wakes a little processor first and a big one if no
// little one is idle (kNormal).
enum class Placement : uint8_t { kNone, kBig, kNormal, kLittle };

// One processor's part. `kind` and `capacity` are set once as the processor starts; the rest are
// used only on a hybrid machine.
struct ProcessorPlacement {
  CoreKind kind = CoreKind::kUnknown;

  // How fast the processor runs, in the architecture's own units, comparable across its kinds:
  // Intel's highest HWP performance level. Zero where unknown.
  uint32_t capacity = 0;

  // The placement of the thread schedule() last woke this processor for, which its next selection
  // prefers, or kNone. Under the scheduler lock.
  Placement wokenFor = Placement::kNone;

  // While the processor runs a thread that might come to belong on the other kind, when it next
  // looks at whether that thread should move, or zero: a little processor's thread that might come
  // to keep it busy, or a big processor's thread that never moves to one. Written by this
  // processor's scheduler and read by its timer interrupt, which sets `lookNow` and asks for the
  // scheduler when the time comes.
  std::atomic_uint64_t lookAt{0};
  std::atomic_bool lookNow{false};

  // Set by the selection that gave up a thread for a processor of the other kind, so completeSwitch
  // places it once it is queued again. Only this processor uses it.
  bool moving = false;
};

// Utilization is the decaying share of recent time a thread spent running, in units of
// kFullUtilization, each microsecond weighted by the capacity of the processor it ran on over the
// largest: a thread running without a break on the largest processor tends to kFullUtilization.
inline constexpr uint32_t kFullUtilization = uint32_t{1} << 20;

// How quickly utilization forgets: what a thread did this long ago counts half as much as what it
// does now.
inline constexpr uint64_t kUtilizationHalfLife = 32000;

// How often a processor looks at whether the thread it runs belongs on the other kind.
inline constexpr uint64_t kPlacementLook = 10000;

// The most processors placement handles, one bit each in the masks below.
inline constexpr unsigned kMaxPlacedProcessors = 64;

// The machine's processors as placement sees them.
struct PlacementTopology {
  unsigned count = 0;

  // One bit per processor of each kind.
  uint64_t big = 0;
  uint64_t little = 0;

  // The processors of each kind in the order a thread wanting that kind takes them: by capacity,
  // largest first, so Intel's favored core leads its kind, then by number.
  uint8_t bigOrder[kMaxPlacedProcessors] = {};
  uint8_t littleOrder[kMaxPlacedProcessors] = {};
  unsigned bigCount = 0;
  unsigned littleCount = 0;

  // Each processor's capacity over the largest, in units of kFullUtilization: what time running
  // there adds to a thread's utilization, against the same time on the largest.
  uint32_t share[kMaxPlacedProcessors] = {};

  // A normal thread becomes busy once its utilization passes `busyAbove`, four fifths of the
  // largest little processor's share, and stops being busy below `busyBelow`, three fifths of it,
  // so a thread near the line does not move every time it wakes.
  uint32_t busyAbove = 0;
  uint32_t busyBelow = 0;
};

// Builds a topology from each processor's kind and capacity. Returns false, leaving `into` as it
// was, unless the machine has both kinds and every processor's kind and capacity are known.
bool buildPlacementTopology(const CoreKind *kinds, const uint32_t *capacities, unsigned count,
                            PlacementTopology &into);

// 2^(-microseconds / kUtilizationHalfLife), where 65536 is one.
uint32_t utilizationDecay(uint64_t microseconds);

// A thread's utilization after `idle` microseconds not running and then `running` microseconds on a
// processor whose share is `share`.
uint32_t accumulateUtilization(uint32_t utilization, uint64_t idle, uint64_t running,
                               uint32_t share);

// Whether a thread with this utilization is busy, given whether it was.
bool busyUtilization(const PlacementTopology &topology, bool wasBusy, uint32_t utilization);

// The processor among `idle` (one bit each) a thread placed `wanted` should wake, or -1 for none:
// `self` first among those of the kind it takes first, since it is awake already, then the kind's
// order.
int choosePlacement(const PlacementTopology &topology, uint64_t idle, unsigned self,
                    Placement wanted);

// The machine's topology while threads are placed by it, or null: on a machine with one kind of
// processor, and with hybrid=0 on the boot command line.
const PlacementTopology *placementTopology();

// Follows the processors' preference as systemPerformancePreference sets it: while it is
// kEfficiency, a normal thread that keeps a little processor busy stays there. Returns the
// preference it replaces. Until the first call, busy threads move, as at every other preference.
PerformancePreference setPlacementPreference(PerformancePreference preference);

// Whether a busy normal thread moves to a big processor, as the preference above has it.
bool placementMovesBusy();

// Reads every processor's kind and capacity once they have all started, and turns placement on if
// the machine is hybrid.
void initializePlacement();

// Called by the timer interrupt, at timer level. Once the processor's look is due, asks its
// scheduler to make it. Returns when the next look is due, or kNoDeadline.
uint64_t placementTimer(uint64_t now);

#ifdef DBG
// Checks the topology, utilization and choice above with made-up processors, then places threads on
// this machine's processors with a made-up topology for a moment and checks where they ran. Defined
// in process/placement_test.cpp.
void placementSelfTest();

// Places threads by `topology` until called again with null, for placementSelfTest: on a machine
// with one kind of processor, as every virtual machine here is, nothing else reaches the
// scheduler's placement.
void overridePlacement(const PlacementTopology *topology);
#endif
} // namespace desktop::kernel

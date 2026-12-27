/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Performance states
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/cpuid.h>
#include <arch/msr.h>
#include <arch/time.h>
#include <base/system/system.h>
#include <iterator>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/performance.h>
#include <kernel/processor.h>

// Chooses each processor's frequency from how busy it has been, or has the processor choose it
// (Intel's HWP), and counts the cycles it ran. See kernel/performance.md.
namespace desktop::kernel {
namespace {
// How often a busy processor looks again, and the shortest window worth judging when it goes idle.
// Shorter windows react faster and cost a timer interrupt each; these are Linux's ondemand defaults
// in spirit, not measured here.
constexpr uint64_t kSamplePeriod = 20000;
constexpr uint64_t kShortestWindow = 5000;

// Busy above this share of a window takes the fastest allowed state. Below it, the slowest state
// that would have been busy at most this share.
constexpr uint64_t kTargetPercent = 80;

// The vendor's performance control registers, the only ones this writes.
constexpr uint32_t kAmdPerformanceControl = 0xc0010062;
constexpr uint32_t kAmdPerformanceLimit = 0xc0010061;
constexpr uint32_t kAmdPerformanceDefinition = 0xc0010064;
constexpr uint32_t kIntelPerformanceControl = 0x199;

// "AuthenticAMD" and "GenuineIntel", by the first four bytes in EBX.
constexpr uint32_t kAmd = 0x68747541;
constexpr uint32_t kIntel = 0x756e6547;

// Intel's hardware-controlled performance (HWP): IA32_PM_ENABLE, which turns it on for the package
// until the next reset, and each processor's IA32_HWP_CAPABILITIES, IA32_HWP_REQUEST and
// IA32_HWP_STATUS.
constexpr uint32_t kHwpEnable = 0x770;
constexpr uint32_t kHwpCapabilities = 0x771;
constexpr uint32_t kHwpRequest = 0x774;
constexpr uint32_t kHwpStatus = 0x777;

// IA32_HWP_STATUS: the guaranteed and highest performance have changed. Each stays set until zero
// is written to it.
constexpr uint64_t kGuaranteedChanged = 1u << 0;
constexpr uint64_t kHighestChanged = 1u << 3;

// IA32_HWP_CAPABILITIES holds a level in each byte, from the lowest: highest, guaranteed, most
// efficient and lowest.
constexpr uint8_t highestLevel(uint64_t capabilities) { return static_cast<uint8_t>(capabilities); }
constexpr uint8_t guaranteedLevel(uint64_t capabilities) {
  return static_cast<uint8_t>(capabilities >> 8);
}
constexpr uint8_t lowestLevel(uint64_t capabilities) {
  return static_cast<uint8_t>(capabilities >> 24);
}

// CPUID leaf 6's EAX: HWP itself and its energy/performance preference field; its ECX: the APERF
// and MPERF cycle counters.
constexpr uint32_t kCpuidHwp = 1u << 7;
constexpr uint32_t kCpuidHwpPreference = 1u << 10;
constexpr uint32_t kCpuidCycleCounters = 1u << 0;

// A hybrid processor, with Intel's performance and efficient cores, sets CPUID leaf 7's EDX bit 15,
// and leaf 0x1A gives each processor's core type in EAX bits 31:24: Intel Atom for an efficient
// core, Intel Core for a performance core.
constexpr uint32_t kCpuidHybrid = 1u << 15;
constexpr uint32_t kCpuidCoreTypeLeaf = 0x1a;
constexpr uint32_t kCoreTypeAtom = 0x20;
constexpr uint32_t kCoreTypeCore = 0x40;

// MPERF counts at a fixed reference frequency and APERF at the frequency the processor runs, both
// only while it runs (C0).
constexpr uint32_t kReferenceCycles = 0xe7;
constexpr uint32_t kActiveCycles = 0xe8;

// The energy/performance preference HWP is asked for at each PerformancePreference: the values
// Linux's intel_pstate names performance, balance_performance, balance_power and power.
constexpr uint8_t kPreferenceValues[] = {0x00, 0x80, 0xc0, 0xff};

// Whether the processors choose their own frequency. Decided by the boot processor before the
// others start, and not changed after.
bool HardwareChooses = false;

// What systemPerformancePreference last set. Until the Power service sets it, balanced as firmware
// and Linux begin.
std::atomic<PerformancePreference> Preference{PerformancePreference::kBalancedPerformance};

bool prefersPerformance() {
  return Preference.load(std::memory_order_relaxed) == PerformancePreference::kPerformance;
}

unsigned family() {
  auto eax = cpuid(1).eax;
  auto base = (eax >> 8) & 0xf;
  return (base == 0xf) ? base + ((eax >> 20) & 0xff) : base;
}

// Whether this processor accepts `control` written to `reg`. AMD's P-state control takes an index
// no greater than the highest P-state the hardware defines (PStateCurLim's PstateMaxVal), and only
// for an enabled P-state definition; Intel's IA32_PERF_CTL takes a ratio and needs Enhanced
// SpeedStep. Anything else is refused, since a model-specific register the processor does not have
// faults when written.
bool accepts(uint32_t reg, uint64_t control) {
  auto vendor = cpuid(0).ebx;
  if ((vendor == kAmd) && (reg == kAmdPerformanceControl) && (family() >= 0x10)) {
    auto highest = (readMsr(kAmdPerformanceLimit) >> 4) & 7;
    return (control <= highest) &&
           (readMsr(kAmdPerformanceDefinition + static_cast<uint32_t>(control)) >> 63);
  }
  if ((vendor == kIntel) && (reg == kIntelPerformanceControl) && (cpuid(1).ecx & (1u << 7))) {
    return control <= 0xffff;
  }
  return false;
}

// Charges the busy time since busySince to the state the processor ran in, and starts counting
// again from `now`. Nothing while idle.
void settle(ProcessorPerformance &performance, uint64_t now) {
  if (!performance.busySince || (now <= performance.busySince)) {
    return;
  }
  auto elapsed = now - performance.busySince;
  performance.busy += elapsed;
  performance.work += elapsed * performance.states[performance.applied].frequency;
  performance.busyIn[performance.applied].fetch_add(elapsed, std::memory_order_relaxed);
  performance.busySince = now;
}

// Asks the hardware for the fastest allowed state while an interactive thread runs or the
// preference is performance, and for the governor's choice otherwise.
void apply(ProcessorPerformance &performance) {
  auto wanted =
      (performance.interactive || prefersPerformance()) ? performance.limit : performance.current;
  if (wanted != performance.applied) {
    writeMsr(performance.controlRegister, performance.states[wanted].control);
    performance.applied = wanted;
    performance.reported.store(wanted, std::memory_order_relaxed);
  }
}

// Judges the window ending now, chooses the state it calls for, and starts a new window. Called on
// the processor itself, at timer level.
void judge(ProcessorPerformance &performance, uint64_t now) {
  settle(performance, now);
  auto elapsed = now - performance.windowStart;
  auto busy = std::min(performance.busy, elapsed);

  auto target = performance.limit;
  if (elapsed && (busy * 100 < elapsed * kTargetPercent)) {
    // The frequency at which this window's work would have kept the processor busy for the target
    // share of it. The slowest state at least that fast.
    auto needed = performance.work * 100 / (elapsed * kTargetPercent);
    for (auto state = performance.count; state-- > performance.limit;) {
      if (performance.states[state].frequency >= needed) {
        target = state;
        break;
      }
    }
  }

  performance.current = target;
  apply(performance);

  performance.windowStart = now;
  performance.busy = 0;
  performance.work = 0;
}

// The HWP request for the thread running: the whole range from the lowest performance to the
// highest, which the processor chooses within, steered by the preference; or, while an interactive
// thread runs, nothing below the guaranteed performance and the preference for performance. Bits
// 7:0 hold the minimum, 15:8 the maximum, 23:16 the desired performance, zero to leave it to the
// processor, and 31:24 the energy/performance preference; the activity window above is left to the
// processor too.
uint64_t hardwareRequest(const ProcessorPerformance &performance) {
  auto minimum = performance.interactive ? performance.guaranteed : performance.lowest;
  auto preference =
      performance.interactive
          ? kPreferenceValues[0]
          : kPreferenceValues[static_cast<uint32_t>(Preference.load(std::memory_order_relaxed))];
  return uint64_t{minimum} | (uint64_t{performance.highest} << 8) | (uint64_t{preference} << 24);
}

// Writes the request for the thread running, if it differs from the one in force.
void applyHardware(ProcessorPerformance &performance) {
  auto request = hardwareRequest(performance);
  if (request != performance.request) {
    writeMsr(kHwpRequest, request);
    performance.request = request;
    performance.reportedRequest.store(static_cast<uint32_t>(request), std::memory_order_relaxed);
  }
}

// Adds what APERF and MPERF advanced since they were last read. They only grow until the processor
// is reset, as a wake from suspend can reset it, so a smaller reading starts the count over.
void countCycles(ProcessorPerformance &performance) {
  auto active = readMsr(kActiveCycles);
  auto reference = readMsr(kReferenceCycles);
  if ((active >= performance.lastActive) && (reference >= performance.lastReference)) {
    performance.activeCycles.fetch_add(active - performance.lastActive, std::memory_order_relaxed);
    performance.referenceCycles.fetch_add(reference - performance.lastReference,
                                          std::memory_order_relaxed);
  }
  performance.lastActive = active;
  performance.lastReference = reference;
}

// Applies a new preference on every processor, at IPI level.
void applyPreference(void *) {
  auto &performance = currentPcb()->performance;
  if (performance.hardware) {
    applyHardware(performance);
  } else if (performance.count) {
    apply(performance);
  }
}

// Where the processors' levels go. Each writes only its own.
struct Levels {
  SystemPerformanceLevels entries[kMaxProcessorInfoCount];
  bool read[kMaxProcessorInfoCount];
};

// On every processor, at IPI level.
void readLevels(void *context) {
  auto &levels = *static_cast<Levels *>(context);
  auto &pcb = *currentPcb();
  if ((pcb.number >= kMaxProcessorInfoCount) || !pcb.performance.hardware) {
    return;
  }
  auto capabilities = readMsr(kHwpCapabilities);
  uint64_t status = 0;
  readMsrSafe(kHwpStatus, status);
  levels.entries[pcb.number] = {.processor = static_cast<uint32_t>(pcb.number),
                                .highest = highestLevel(capabilities),
                                .guaranteed = guaranteedLevel(capabilities),
                                .highestChanged = (status & kHighestChanged) != 0,
                                .guaranteedChanged = (status & kGuaranteedChanged) != 0};
  levels.read[pcb.number] = true;
}

struct Installation {
  unsigned number;
  uint32_t controlRegister;
  const PerformanceState *states;
  size_t count;
  unsigned limit;
};

// Runs on every processor at IPI level, above the timer, so the target's governor is never mid-way
// through an update.
void install(void *context) {
  const auto &installation = *static_cast<const Installation *>(context);
  auto &pcb = *currentPcb();
  if (pcb.number != installation.number) {
    return;
  }

  auto &performance = pcb.performance;
  auto sameStates =
      (performance.count == installation.count) &&
      std::equal(installation.states, installation.states + installation.count, performance.states,
                 [](const auto &left, const auto &right) {
                   return (left.frequency == right.frequency) && (left.control == right.control);
                 });

  std::copy_n(installation.states, installation.count, performance.states);
  performance.count = static_cast<unsigned>(installation.count);
  performance.controlRegister = installation.controlRegister;
  performance.limit = installation.limit;
  if (!performance.count) {
    performance.reported.store(kNoPerformanceState, std::memory_order_relaxed);
    return;
  }

  // New states start at the fastest allowed until the first window is judged; a new limit only
  // moves a processor faster than it.
  if (!sameStates || (performance.current < performance.limit)) {
    performance.current = performance.limit;
  }
  performance.applied = performance.current;
  writeMsr(performance.controlRegister, performance.states[performance.applied].control);
  performance.reported.store(performance.applied, std::memory_order_relaxed);

  auto now = getMonotonicTicks();
  performance.windowStart = now;
  performance.busy = 0;
  performance.work = 0;
  performance.busySince = (pcb.currentThread != pcb.idleThread.get()) ? now : 0;
  apply(performance);
}
} // namespace

// Gives placement this processor's kind on a hybrid Intel processor, from its core type. Its
// capacity comes later, once HWP is on (initializePerformance). See
// kernel/scheduling.md#placement.
static void initializePlacementKind() {
  auto vendor = cpuid(0);
  if ((vendor.ebx != kIntel) || (vendor.eax < kCpuidCoreTypeLeaf) ||
      !(cpuid(7).edx & kCpuidHybrid)) {
    return;
  }

  auto type = cpuid(kCpuidCoreTypeLeaf).eax >> 24;
  currentPcb()->placement.kind = (type == kCoreTypeCore)   ? CoreKind::kBig
                                 : (type == kCoreTypeAtom) ? CoreKind::kLittle
                                                           : CoreKind::kUnknown;
}

void initializePerformance() {
  auto &pcb = *currentPcb();
  auto &performance = pcb.performance;
  auto power = cpuid(6);
  initializePlacementKind();
  if (power.ecx & kCpuidCycleCounters) {
    performance.countsCycles = true;
    performance.lastActive = readMsr(kActiveCycles);
    performance.lastReference = readMsr(kReferenceCycles);
  }

  // HWP is all or nothing: once on, IA32_PERF_CTL no longer sets the frequency, so it is turned on
  // for every processor or none, as the boot processor finds it. hwp=0 leaves it off for the
  // governor, which then uses the processor's _PSS.
  if (pcb.number == 0) {
    HardwareChooses = (cpuid(0).ebx == kIntel) && (power.eax & kCpuidHwp) &&
                      (power.eax & kCpuidHwpPreference) && commandLineNumber("hwp", 1);
  }
  if (!HardwareChooses) {
    return;
  }

  writeMsr(kHwpEnable, 1);
  auto capabilities = readMsr(kHwpCapabilities);
  performance.highest = highestLevel(capabilities);
  performance.guaranteed = guaranteedLevel(capabilities);
  performance.lowest = lowestLevel(capabilities);

  // Cleared, so a change it reports later came after boot.
  uint64_t status = 0;
  if (readMsrSafe(kHwpStatus, status) && status) {
    writeMsr(kHwpStatus, 0);
  }

  // Placement's capacity is the highest performance, which Intel scales to compare across the
  // kinds. Only here: Intel allows reading HWP's other registers only once HWP is on (the SDM's
  // "Enabling HWP"), so the boot processor cannot read this before turning it on, and with hwp=0 no
  // processor can.
  pcb.placement.capacity = performance.highest;
  performance.hardware = true;
  performance.request = ~uint64_t{0};
  applyHardware(performance);
  DbgPrintf("Processor %u chooses its own frequency: performance %u to %u, guaranteed %u",
            pcb.number, performance.lowest, performance.highest, performance.guaranteed);
}

void resumePerformanceState() {
  auto &performance = currentPcb()->performance;
  if (performance.countsCycles) {
    performance.lastActive = readMsr(kActiveCycles);
    performance.lastReference = readMsr(kReferenceCycles);
  }
  if (performance.hardware) {
    writeMsr(kHwpEnable, 1);
    writeMsr(kHwpRequest, performance.request);
  } else if (performance.count) {
    writeMsr(performance.controlRegister, performance.states[performance.applied].control);
  }
}

uint32_t referenceCycleMegahertz() {
  return currentPcb()->performance.countsCycles
             ? static_cast<uint32_t>((TscRate.hertz() + 500000) / 1000000)
             : 0;
}

SystemCallError readPerformanceLevels(SystemPerformanceLevels *entries, size_t capacity,
                                      size_t &count) {
  if (!HardwareChooses) {
    return SystemCallError::kNoCall;
  }

  Levels levels = {};
  ipiCall(readLevels, &levels);

  count = 0;
  for (size_t number = 0; (number < kMaxProcessorInfoCount) && (count < capacity); ++number) {
    if (levels.read[number]) {
      entries[count++] = levels.entries[number];
    }
  }
  return SystemCallError::kSuccess;
}

SystemCallError setPerformancePreference(PerformancePreference preference) {
  if (static_cast<uint32_t>(preference) >= std::size(kPreferenceValues)) {
    return SystemCallError::kInvalid;
  }
  Preference.store(preference, std::memory_order_relaxed);
  ipiCall(applyPreference);
  return SystemCallError::kSuccess;
}

SystemCallError setPerformanceStates(unsigned number, uint32_t controlRegister,
                                     const PerformanceState *states, size_t count, uint32_t limit) {
  // The processor chooses its own frequency; there is nothing for a table to do.
  if (HardwareChooses) {
    return SystemCallError::kNoCall;
  }
  if ((count > kMaxPerformanceStates) || (count && (limit >= count))) {
    return SystemCallError::kInvalid;
  }

  // Every processor here is the same model, so this one's registers answer for the target.
  for (size_t index = 0; index < count; ++index) {
    if (!accepts(controlRegister, states[index].control)) {
      return SystemCallError::kInvalid;
    }
    if ((index > 0) && (states[index].frequency > states[index - 1].frequency)) {
      return SystemCallError::kInvalid;
    }
  }

  Installation installation = {.number = number,
                               .controlRegister = controlRegister,
                               .states = states,
                               .count = count,
                               .limit = limit};
  ipiCall(install, &installation);
  return SystemCallError::kSuccess;
}

void performanceSwitch(bool toIdle, bool interactive, uint64_t now) {
  // Raised before finding the processor, so a thread changing its own class is not moved to
  // another one partway through.
  InterruptProtection::Region protection(Irql::kTimer);
  auto &performance = currentPcb()->performance;
  if (performance.countsCycles) {
    countCycles(performance);
  }

  // As with the governor below, leaving the interactive state waits for the next thread.
  if (performance.hardware) {
    performance.interactive = !toIdle && interactive;
    if (!toIdle) {
      applyHardware(performance);
    }
    return;
  }

  if (!performance.count) {
    return;
  }

  if (toIdle) {
    settle(performance, now);
    performance.busySince = 0;

    // The frequency matters only while running, so leaving the interactive state waits for the
    // next thread rather than costing a register write now.
    performance.interactive = false;

    // Going idle ends a window as well as a timer would, and lets the processor sleep through
    // what would have been the next look.
    if (now - performance.windowStart >= kShortestWindow) {
      judge(performance, now);
    }
    if (performance.due) {
      withdrawPreemption(performance.due);
      performance.due = 0;
    }
    return;
  }

  // From one thread to another, or the running thread changing its class.
  if (performance.busySince) {
    settle(performance, now);
    performance.interactive = interactive;
    apply(performance);
    return;
  }

  // A window that began long before this wake is mostly idle time that says nothing about the work
  // starting now.
  if (now - performance.windowStart >= kSamplePeriod) {
    performance.windowStart = now;
    performance.busy = 0;
    performance.work = 0;
  }
  performance.busySince = now;
  performance.interactive = interactive;
  apply(performance);

  if (!performance.due) {
    performance.due = now + kSamplePeriod;
    requestPreemption(performance.due);
  }
}

uint64_t performanceTimer(uint64_t now) {
  auto &performance = currentPcb()->performance;
  if (!performance.count || !performance.due || (now < performance.due)) {
    return performance.due ? performance.due : kNoDeadline;
  }

  judge(performance, now);
  performance.due = performance.busySince ? now + kSamplePeriod : 0;
  return performance.due ? performance.due : kNoDeadline;
}
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Performance states
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/msr.h>
#include <arch/time.h>
#include <kernel/kernel.h>
#include <kernel/performance.h>
#include <kernel/processor.h>

// Chooses each processor's frequency from how busy it has been. See kernel/performance.md.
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

struct CpuidRegisters {
  uint32_t eax, ebx, ecx, edx;
};

CpuidRegisters cpuid(uint32_t leaf) {
  CpuidRegisters registers;
  asm volatile("cpuid"
               : "=a"(registers.eax), "=b"(registers.ebx), "=c"(registers.ecx), "=d"(registers.edx)
               : "a"(leaf), "c"(0));
  return registers;
}

// "AuthenticAMD" and "GenuineIntel", by the first four bytes in EBX.
constexpr uint32_t kAmd = 0x68747541;
constexpr uint32_t kIntel = 0x756e6547;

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

// Asks the hardware for the fastest allowed state while an interactive thread runs, and for the
// governor's choice otherwise.
void apply(ProcessorPerformance &performance) {
  auto wanted = performance.interactive ? performance.limit : performance.current;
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

void resumePerformanceState() {
  auto &performance = currentPcb()->performance;
  if (performance.count) {
    writeMsr(performance.controlRegister, performance.states[performance.applied].control);
  }
}

SystemCallError setPerformanceStates(unsigned number, uint32_t controlRegister,
                                     const PerformanceState *states, size_t count, uint32_t limit) {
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

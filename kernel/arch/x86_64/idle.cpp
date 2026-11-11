/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Idle states
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/port.h>
#include <arch/time.h>
#include <bit>
#include <kernel/commandline.h>
#include <kernel/idle.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>

// What a processor does when it has nothing to run. See kernel/idle.md.
//
// Until the Acpi service hands over _CST, every processor halts. Halting stops the clock but leaves
// the core powered; the deeper states _CST describes power it down, and entering one costs its exit
// latency on the next wakeup. So a deeper state is chosen only when the processor's next timer is
// far enough away and recent idle periods suggest no interrupt will end this one sooner.
namespace desktop::kernel {
namespace {
// How much longer than its exit latency an idle period must be for a state to pay for itself:
// Linux's ACPI factor, absent measurements of what entering and leaving costs here.
constexpr uint64_t kResidencyFactor = 2;

// Of the last eight measured idle periods, how many may have been shorter than the shallowest deep
// state's residency before deep states are avoided.
constexpr int kShortPeriodLimit = 4;

// When recent short periods keep a processor shallow although its next timer is far, it is woken
// after this many times the deep state's residency to choose again. Each such wake is a long period
// in the history, so a burst of short ones costs a few of these before the processor goes deep,
// rather than the whole quiet stretch that follows the burst. Linux keeps its tick for the same
// reason.
//
// At least kMinimumPromotion apart, so a state with a tiny latency cannot turn this into an
// interrupt every few microseconds.
constexpr uint64_t kPromotionFactor = 2;
constexpr uint64_t kMinimumPromotion = 1000;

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

// MONITOR and MWAIT, with MWAIT able to treat an interrupt as a break event while interrupts are
// disabled (leaf 5 ECX bits 0 and 1). The idle loop needs the latter: it waits with interrupts off
// so it can measure the period before the interrupt is serviced.
bool mwaitUsable() {
  if (!(cpuid(1).ecx & (1u << 3)) || (cpuid(0).eax < 5)) {
    return false;
  }
  return (cpuid(5).ecx & 3) == 3;
}

// Whether the local APIC timer keeps counting in every idle state (leaf 6 EAX bit 2, ARAT). Without
// it a deeper state could sleep through the timer that should have ended it.
bool timerSurvivesIdle() { return (cpuid(0).eax >= 6) && (cpuid(6).eax & (1u << 2)); }

uint64_t residency(const IdleState &state) {
  return uint64_t{state.exitLatency} * kResidencyFactor;
}

// The deepest state worth entering now, and if the history alone ruled out a deeper one, when to
// wake and choose again (otherwise zero). Called with interrupts disabled.
struct Choice {
  unsigned state = 0;
  uint64_t promoteAt = 0;
};

Choice chooseState(ProcessorControlBlock &pcb, uint64_t now) {
  if (pcb.idleStateCount <= 1) {
    return {};
  }

  auto deadline = nextLocalDeadline();
  auto available =
      (deadline == kNoDeadline) ? kNoDeadline : ((deadline > now) ? deadline - now : 0);

  auto state = pcb.idleStateCount - 1;
  while ((state > 0) && (available < residency(pcb.idleStates[state]))) {
    --state;
  }
  if (!state) {
    return {};
  }

  if (std::popcount(pcb.shortIdleHistory) > kShortPeriodLimit) {
    auto wait = std::max(residency(pcb.idleStates[state]) * kPromotionFactor, kMinimumPromotion);
    return {0, (available > wait) ? now + wait : 0};
  }
  return {state, 0};
}

// Records a measured period, for the next choice and for systemProcessorInfo.
void record(ProcessorControlBlock &pcb, unsigned state, uint64_t microseconds) {
  pcb.idleStateEntries[state].fetch_add(1, std::memory_order_relaxed);
  pcb.idleStateMicroseconds[state].fetch_add(microseconds, std::memory_order_relaxed);

  auto shortPeriod = (pcb.idleStateCount > 1) && (microseconds < residency(pcb.idleStates[1]));
  pcb.shortIdleHistory = static_cast<uint8_t>((pcb.shortIdleHistory << 1) | shortPeriod);
}

struct Installation {
  unsigned number;
  const IdleState *states;
  size_t count;
};

// Runs on every processor, with interrupts disabled, so the target's idle loop is never between
// choosing a state and entering it.
void install(void *context) {
  const auto &installation = *static_cast<const Installation *>(context);
  auto &pcb = *currentPcb();
  if (pcb.number != installation.number) {
    return;
  }

  std::copy_n(installation.states, installation.count, pcb.idleStates);
  pcb.idleStateCount = static_cast<unsigned>(installation.count);
  pcb.shortIdleHistory = 0;
}
} // namespace

SystemCallError setIdleStates(unsigned number, const IdleState *states, size_t count) {
  if (count > kMaxIdleStates) {
    return SystemCallError::kInvalid;
  }

  // Every processor here is the same model, so this one's features answer for the target.
  for (size_t index = 0; index < count; ++index) {
    const auto &state = states[index];
    switch (state.entry) {
    case IdleEntry::kHalt:
      break;
    case IdleEntry::kMwait:
      if (!mwaitUsable()) {
        return SystemCallError::kInvalid;
      }
      break;
    case IdleEntry::kIoRead:
      if ((index == 0) || (state.address > 0xffff)) {
        return SystemCallError::kInvalid;
      }
      break;
    default:
      return SystemCallError::kInvalid;
    }

    if ((index > 0) && !timerSurvivesIdle()) {
      return SystemCallError::kInvalid;
    }
    if ((index > 0) && (state.exitLatency < states[index - 1].exitLatency)) {
      return SystemCallError::kInvalid;
    }
  }

  // idledepth= limits how deep any processor goes, for asking whether a fault needs deep states.
  count = std::min<uint64_t>(count, commandLineNumber("idledepth", kMaxIdleStates) + 1);

  Installation installation = {.number = number, .states = states, .count = count};
  ipiCall(install, &installation);
  return SystemCallError::kSuccess;
}

void idleForever() {
  // The line MWAIT watches. Nothing writes it, so only an interrupt ends the wait. On this
  // processor's idle stack, so no other processor's stores land in it.
  alignas(64) volatile uint8_t monitored[64] = {};

  for (;;) {
    // With interrupts enabled, since a timer that has come due is expired here.
    timerQueueIdle();

    asm volatile("cli" ::: "memory");
    auto &pcb = *currentPcb();

    if (!pcb.idleStateCount) {
      // Nothing to choose between. Atomic with the check above: an interrupt arriving after cli is
      // held until STI, and the instruction after STI still runs, so HLT is entered first.
      pcb.idleStateEntries[0].fetch_add(1, std::memory_order_relaxed);
      asm volatile("sti; hlt" ::: "memory");
      continue;
    }

    auto started = getMonotonicTicks();
    auto choice = chooseState(pcb, started);
    auto state = choice.state;
    const auto &chosen = pcb.idleStates[state];

    // Only lowers the deadline; if a thread runs first, the early interrupt only reschedules.
    if (choice.promoteAt) {
      requestPreemption(choice.promoteAt);
    }

    switch (chosen.entry) {
    case IdleEntry::kHalt:
      // HLT with interrupts disabled would never end, so this period cannot be measured.
      pcb.idleStateEntries[state].fetch_add(1, std::memory_order_relaxed);
      pcb.shortIdleHistory = static_cast<uint8_t>(pcb.shortIdleHistory << 1);
      asm volatile("sti; hlt" ::: "memory");
      continue;

    case IdleEntry::kMwait:
      asm volatile("monitor" ::"a"(monitored), "c"(0), "d"(0));
      asm volatile("mwait" ::"a"(chosen.address), "c"(1) : "memory");
      break;

    case IdleEntry::kIoRead:
      // The read is the request; the chipset stops the core before it completes, and a pending
      // interrupt ends the state even with interrupts disabled.
      (void)readPort8(static_cast<uint16_t>(chosen.address));
      break;
    }

    record(pcb, state, getMonotonicTicks() - started);
    asm volatile("sti" ::: "memory");
  }
}
} // namespace desktop::kernel

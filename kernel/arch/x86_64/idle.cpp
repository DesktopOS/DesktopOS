/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Idle states
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/cpuid.h>
#include <arch/port.h>
#include <arch/time.h>
#include <kernel/commandline.h>
#include <kernel/idle.h>
#include <kernel/idlechoice.h>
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

// The state worth entering now, from the processor's next timer and its recent periods. Called with
// interrupts disabled.
idle::Choice chooseState(ProcessorControlBlock &pcb, uint64_t now) {
  auto deadline = nextLocalDeadline();
  auto available =
      (deadline == kNoDeadline) ? idle::kNoTimer : ((deadline > now) ? deadline - now : 0);
  return idle::choose(pcb.idleStates, pcb.idleStateCount, available, pcb.idleHistory);
}

// Records a measured period, for the next choice and for systemProcessorInfo.
void record(ProcessorControlBlock &pcb, unsigned state, uint64_t microseconds) {
  pcb.idleStateEntries[state].fetch_add(1, std::memory_order_relaxed);
  pcb.idleStateMicroseconds[state].fetch_add(microseconds, std::memory_order_relaxed);
  pcb.idleHistory.record(microseconds);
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
  pcb.idleHistory.clear();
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
    if (choice.promoteAfter) {
      requestPreemption(started + choice.promoteAfter);
    }

    switch (chosen.entry) {
    case IdleEntry::kHalt:
      // HLT with interrupts disabled would never end, so this period cannot be measured.
      pcb.idleStateEntries[state].fetch_add(1, std::memory_order_relaxed);
      pcb.idleHistory.record(idle::History::kUnmeasured);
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

    case IdleEntry::kWait:
      // setIdleStates takes none.
      break;
    }

    record(pcb, state, getMonotonicTicks() - started);
    asm volatile("sti" ::: "memory");
  }
}
} // namespace desktop::kernel

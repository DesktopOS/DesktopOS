/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Idle processors
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/performance.h>
#include <iterator>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/idle.h>
#include <kernel/idlechoice.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/timer.h>

// What a processor does when it has nothing to run. See kernel/idle.md.
namespace desktop::kernel {
// Waits for an interrupt with the processor's power off, which loses its general registers
// (kernel.S). Called with interrupts masked, which one ends the wait in spite of.
extern "C" void waitWithoutPower();

namespace {
// What an Apple processor can do: stop its clock, or turn its own power off, which takes it about
// 10 microseconds to come back from, as OpenBSD has it.
constexpr IdleState kAppleStates[] = {
    {.entry = IdleEntry::kWait, .address = 0, .exitLatency = 1},
    {.entry = IdleEntry::kWait, .address = 1, .exitLatency = 10},
};

// Takes the states up, at IPI level, so that no idle loop is between choosing one and entering it.
void install(void *context) {
  auto count = static_cast<const unsigned *>(context)[currentPcb()->number];
  auto &pcb = *currentPcb();
  std::copy_n(kAppleStates, count, pcb.idleStates);
  pcb.idleStateCount = count;
  pcb.idleHistory.clear();
}
} // namespace

void initializeIdle(const boot::ProcessorDescription *processors, size_t count) {
  // idledepth= limits how deep any processor goes, for asking whether a fault needs deep states.
  auto states = static_cast<unsigned>(
      std::min<uint64_t>(std::size(kAppleStates), commandLineNumber("idledepth", 1) + 1));

  unsigned counts[boot::kMaxProcessors] = {};
  unsigned deep = 0;
  for (size_t number = 0; number < processorCount(); ++number) {
    auto affinity = pcb(static_cast<int>(number))->apicId;
    if (std::any_of(processors, processors + count, [&](const auto &each) {
          return (each.affinity == affinity) && each.turnsOffToWait;
        })) {
      counts[number] = states;
      ++deep;
    }
  }
  if (!deep) {
    return;
  }
  ipiCall(install, counts);
  DbgPrintf("Idle processors: %u of %lu with %u states", deep,
            static_cast<unsigned long>(processorCount()), states);
}

// No program knows of states the kernel does not.
SystemCallError setIdleStates(unsigned, const IdleState *, size_t) {
  return SystemCallError::kNoCall;
}

void idleForever() {
  for (;;) {
    // With interrupts enabled, since a timer that has come due is expired here.
    timerQueueIdle();

    auto &pcb = *currentPcb();
    if (!pcb.idleStateCount) {
      // Nothing to choose between.
      pcb.idleStateEntries[0].fetch_add(1, std::memory_order_relaxed);
      asm volatile("msr daifclr, #3\n"
                   "wfi");
      continue;
    }

    // One that arrives from here on ends the wait, at once if it comes first, and is taken after.
    asm volatile("msr daifset, #3" ::: "memory");
    auto started = getMonotonicTicks();
    auto deadline = nextLocalDeadline();
    auto available = (deadline == kNoDeadline) ? idle::kNoTimer
                                               : ((deadline > started) ? deadline - started : 0);
    auto choice = idle::choose(pcb.idleStates, pcb.idleStateCount, available, pcb.idleHistory);

    // Only lowers the deadline; if a thread runs first, the early interrupt only reschedules.
    if (choice.promoteAfter) {
      requestPreemption(started + choice.promoteAfter);
    }

    if (pcb.idleStates[choice.state].address) {
      waitWithoutPower();
    } else {
      asm volatile("dsb sy\n"
                   "wfi" ::
                       : "memory");
    }

    // Before the interrupt is taken, so that its handler's time is not counted.
    auto spent = getMonotonicTicks() - started;
    pcb.idleStateEntries[choice.state].fetch_add(1, std::memory_order_relaxed);
    pcb.idleStateMicroseconds[choice.state].fetch_add(spent, std::memory_order_relaxed);
    pcb.idleHistory.record(spent);
    asm volatile("msr daifclr, #3" ::: "memory");
  }
}
} // namespace desktop::kernel

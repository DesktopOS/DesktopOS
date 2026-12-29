/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple interrupt controller
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/aic.h>
#include <arch/exception.h>
#include <arch/interrupt_controller.h>
#include <arch/pte.h>
#include <atomic>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>

// The AIC2 of an M1 Pro, for the lines devices are wired to, and what goes around it: the timers
// and the interrupt processors raise on each other are each processor's own, and reach it as FIQs
// with no controller between. OpenBSD's aplintc.c is the reference.
//
// The controller gives each line to any processor whose IRQs are unmasked. There is no choosing, so
// what the kernel asks for is not kept, and no priority, so a level is held by masking IRQs in the
// interrupted code's PSTATE. FIQs are never masked that way: one bit would hold out the interrupts
// between processors along with the timers, and nothing could reach a processor at the timers'
// level. What a level keeps out is held at its source instead.

namespace desktop::kernel {
namespace {
/**********************************************************
 *   Registers
 **********************************************************/

constexpr size_t kInformation = 0x0004;
constexpr size_t kLimits = 0x000c;
constexpr size_t kConfiguration = 0x0014;
constexpr uint32_t kConfigurationEnable = 1 << 0;

// In both of the first two: how many lines a die has, and the number of its last die or how many
// there could be.
constexpr uint32_t linesOf(uint32_t value) { return value & 0xffff; }
constexpr uint32_t diesOf(uint32_t value) { return (value >> 24) & 0xf; }

// From here, for each die there could be: a word for each line there could be, which the kernel
// leaves as it is, then sets of a bit for each line. Writing a one raises a line from software,
// withdraws that, masks the line and unmasks it.
constexpr size_t kLineRegisters = 0x2000;
constexpr size_t kBitSets = 5;

size_t Raise;
size_t Withdraw;
size_t Mask;
size_t Unmask;
size_t DieStride;

// Reading the event register takes the next line that is up, and masks it.
constexpr uint32_t kEventWired = 1;
constexpr uint32_t eventKind(uint32_t event) { return (event >> 16) & 0xff; }
constexpr uint32_t eventDie(uint32_t event) { return event >> 24; }
constexpr uint32_t eventLine(uint32_t event) { return event & 0xffff; }

volatile uint8_t *Registers;
volatile uint32_t *Event;
unsigned LinesPerDie;

// Apple's own system registers. A processor raises the interrupt between processors on one of its
// own cluster through the first, and on any through the second, and the third says whether one is
// pending here and clears it.
#define IPI_LOCAL "s3_5_c15_c0_0"
#define IPI_GLOBAL "s3_5_c15_c0_1"
#define IPI_STATUS "s3_5_c15_c1_1"

// The performance counters', which can raise a FIQ too. The kernel uses neither, and turns that
// off.
#define COUNTER_CONTROL "s3_1_c15_c0_0"
#define SHARED_COUNTER_CONTROL "s3_7_c15_c0_4"
constexpr uint64_t kCounterInterrupt = (7 << 8) | (1 << 11);
constexpr uint64_t kSharedCounterInterrupt = 7 << 16;

// CNTP_CTL_EL0 and CNTV_CTL_EL0.
constexpr uint64_t kTimerEnabled = 1 << 0;
constexpr uint64_t kTimerMasked = 1 << 1;
constexpr uint64_t kTimerDue = 1 << 2;

// The devicetree numbers the timers a processor has at EL1 2 and 3, among those private to it.
constexpr unsigned kPhysicalTimer = kPrivateInterruptBase + 2;
constexpr unsigned kVirtualTimer = kPrivateInterruptBase + 3;

uint32_t readRegister(size_t offset) {
  return *reinterpret_cast<volatile const uint32_t *>(Registers + offset);
}

void writeRegister(size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(Registers + offset) = value;
}

// Writes the one bit that is a line's, in one of the sets above.
void writeLine(size_t set, unsigned interrupt) {
  auto line = interrupt - kSharedInterruptBase;
  auto within = line % LinesPerDie;
  writeRegister(set + (line / LinesPerDie) * DieStride + (within / 32) * sizeof(uint32_t),
                1u << (within % 32));
}

/**********************************************************
 *   Wired lines
 **********************************************************/

// The controller has one mask bit for each line, and masks a line itself when it gives it to a
// processor, so what the bit should be once the line has been serviced is kept here.
//
// Whichever of unmask and end comes last does the unmasking: until the line's service ends, only
// the processor servicing it can have it.
constexpr uint8_t kLineMasked = 1 << 0;    // the kernel masked it, or never enabled it
constexpr uint8_t kLineInService = 1 << 1; // between acknowledge and end
constexpr uint8_t kLineRaised = 1 << 2;    // raised from software, until it is acknowledged
std::atomic<uint8_t> *Lines;

std::atomic<uint8_t> &stateOf(unsigned interrupt) {
  return Lines[interrupt - kSharedInterruptBase];
}

bool isWired(unsigned interrupt) { return interrupt >= kSharedInterruptBase; }

// Unmasks a line nothing holds masked. Another processor may be masking it meanwhile, which has to
// win.
void open(unsigned interrupt) {
  writeLine(Unmask, interrupt);
  if (stateOf(interrupt).load(std::memory_order_seq_cst) & kLineMasked) {
    writeLine(Mask, interrupt);
  }
}

void mask(unsigned interrupt) {
  if (isWired(interrupt)) {
    stateOf(interrupt).fetch_or(kLineMasked, std::memory_order_seq_cst);
    writeLine(Mask, interrupt);
  }
}

void unmask(unsigned interrupt) {
  if (isWired(interrupt)) {
    auto before =
        stateOf(interrupt).fetch_and(static_cast<uint8_t>(~kLineMasked), std::memory_order_seq_cst);
    if (!(before & kLineInService)) {
      open(interrupt);
    }
  }
}

// A processor's timers and software interrupts need no enabling here: initializeProcessor leaves
// the first masked at the timer, and the second are only raised by the kernel.
void enable(unsigned interrupt, Irql) { unmask(interrupt); }

// Whether a line is a level or an edge is wired into the controller.
void configure(unsigned, bool) {}

void route(unsigned, uint64_t) {}

// What software raises stays raised until it is withdrawn, which acknowledge does.
void setPending(unsigned interrupt) {
  stateOf(interrupt).fetch_or(kLineRaised, std::memory_order_seq_cst);
  writeLine(Raise, interrupt);
}

// Reads the next line that is up. Its number, or kNoInterrupt.
unsigned acknowledgeWired(uint64_t &token) {
  auto event = *Event;
  if (eventKind(event) != kEventWired) {
    return kNoInterrupt;
  }

  auto interrupt = kSharedInterruptBase + eventDie(event) * LinesPerDie + eventLine(event);
  auto &state = stateOf(interrupt);
  auto before = state.fetch_or(kLineInService, std::memory_order_seq_cst);
  if (before & kLineRaised) {
    state.fetch_and(static_cast<uint8_t>(~kLineRaised), std::memory_order_seq_cst);
    writeLine(Withdraw, interrupt);
  }

  token = interrupt;
  return interrupt;
}

/**********************************************************
 *   Interrupts between processors
 *
 *   There is one, so what it is for is a word in the target's control block, a bit for each of the
 *   kernel's software interrupts.
 **********************************************************/

constexpr uint32_t kSoftwareInterrupts = (1 << kSchedulerInterrupt) | (1 << kDpcInterrupt) |
                                         (1 << kIpiInterrupt) | (1 << kHaltInterrupt);

// Those that a processor at `level` takes. The two dispatch-level ones it always does, to mark for
// later itself (dispatchInterrupt).
uint32_t takenAt(Irql level) {
  auto taken = kSoftwareInterrupts;
  if (level >= Irql::kIpi) {
    taken &= ~(1u << kIpiInterrupt);
  }
  if (level >= Irql::kHigh) {
    taken &= ~(1u << kHaltInterrupt);
  }
  return taken;
}

void signal(uint64_t affinity) {
  auto processor = affinity & 0xff;
  auto cluster = (affinity >> 8) & 0xff;

  // The word is written before the interrupt says to read it. With interrupts masked, since the
  // first register means this processor's cluster, and a thread could move to another's.
  uint64_t daif;
  asm volatile("mrs %0, daif\n"
               "msr daifset, #3\n"
               "dsb ish"
               : "=r"(daif)::"memory");
  if (cluster == ((readAffinity() >> 8) & 0xff)) {
    asm volatile("msr " IPI_LOCAL ", %0\n"
                 "isb" ::"r"(processor)
                 : "memory");
  } else {
    asm volatile("msr " IPI_GLOBAL ", %0\n"
                 "isb" ::"r"(processor | (cluster << 16))
                 : "memory");
  }
  asm volatile("msr daif, %0" ::"r"(daif) : "memory");
}

void send(ProcessorControlBlock &target, unsigned interrupt) {
  target.softwareInterrupts.fetch_or(1u << interrupt, std::memory_order_release);
  signal(target.apicId);
}

void sendOthers(unsigned interrupt) {
  for (uint_fast32_t i = 0; i < NumProcessors; ++i) {
    if (auto block = pcb(static_cast<int>(i)); block != currentPcb()) {
      send(*block, interrupt);
    }
  }
}

unsigned acknowledgeSoftware(ProcessorControlBlock &block, Irql level) {
  uint64_t pending;
  asm volatile("mrs %0, " IPI_STATUS : "=r"(pending));
  if (pending & 1) {
    // Cleared before the word is read, so a bit set after that raises it again.
    asm volatile("msr " IPI_STATUS ", %0\n"
                 "isb" ::"r"(uint64_t{1})
                 : "memory");
  }

  auto waiting = block.softwareInterrupts.load(std::memory_order_acquire) & takenAt(level);
  if (!waiting) {
    return kNoInterrupt;
  }

  // The highest number first, which is the highest level.
  auto interrupt = 31 - static_cast<unsigned>(__builtin_clz(waiting));
  block.softwareInterrupts.fetch_and(~(1u << interrupt), std::memory_order_acquire);
  return interrupt;
}

/**********************************************************
 *   Timers
 **********************************************************/

uint64_t readTimer(unsigned interrupt) {
  uint64_t control;
  if (interrupt == kVirtualTimer) {
    asm volatile("mrs %0, cntv_ctl_el0" : "=r"(control));
  } else {
    asm volatile("mrs %0, cntp_ctl_el0" : "=r"(control));
  }
  return control;
}

void writeTimer(unsigned interrupt, uint64_t control) {
  if (interrupt == kVirtualTimer) {
    asm volatile("msr cntv_ctl_el0, %0\n"
                 "isb" ::"r"(control)
                 : "memory");
  } else {
    asm volatile("msr cntp_ctl_el0, %0\n"
                 "isb" ::"r"(control)
                 : "memory");
  }
}

// PSTATE.I, in SPSR_EL1 and DAIF alike.
constexpr uint64_t kIrqMask = 1 << 7;

// What a level holds out here, in ProcessorControlBlock::interruptsHeld.
constexpr uint8_t kHeldWired = 1 << 0;
constexpr uint8_t kHeldPhysicalTimer = 1 << 1;
constexpr uint8_t kHeldVirtualTimer = 1 << 2;
constexpr uint8_t kHeldSoftware = 1 << 3;

constexpr struct {
  unsigned interrupt;
  uint8_t held;
} kTimers[] = {{kVirtualTimer, kHeldVirtualTimer}, {kPhysicalTimer, kHeldPhysicalTimer}};

// A timer raises its FIQ for as long as it is due, enabled and not masked. At a level that keeps
// timers out it is masked here, and release unmasks it.
unsigned acknowledgeTimer(ProcessorControlBlock &block, Irql level) {
  for (const auto &timer : kTimers) {
    auto control = readTimer(timer.interrupt);
    if ((control & (kTimerEnabled | kTimerMasked | kTimerDue)) != (kTimerEnabled | kTimerDue)) {
      continue;
    }
    if (level < Irql::kTimer) {
      return timer.interrupt;
    }
    writeTimer(timer.interrupt, control | kTimerMasked);
    block.interruptsHeld |= timer.held;
  }
  return kNoInterrupt;
}

/**********************************************************
 *   The controller
 **********************************************************/

// A FIQ from something else would arrive again as soon as it was returned from, with nothing said.
// Some that find nothing are to be expected, where what raised one was dealt with first, but not
// so many in a row.
constexpr unsigned kUnexplainedLimit = 100000;

unsigned acknowledgeFast() {
  auto &block = *currentPcb();
  auto level = getIrql();

  auto interrupt = acknowledgeSoftware(block, level);
  if (interrupt == kNoInterrupt) {
    interrupt = acknowledgeTimer(block, level);
  }

  auto waiting = block.softwareInterrupts.load(std::memory_order_relaxed) & ~takenAt(level);
  if (waiting) {
    block.interruptsHeld |= kHeldSoftware;
  }

  if ((interrupt != kNoInterrupt) || block.interruptsHeld) {
    block.unexplainedInterrupts = 0;
  } else if (++block.unexplainedInterrupts == kUnexplainedLimit) {
    panic("A fast interrupt keeps arriving that no timer or processor raised");
  }
  return interrupt;
}

unsigned acknowledge(bool fast, uint64_t &token) {
  token = 0;
  return fast ? acknowledgeFast() : acknowledgeWired(token);
}

// The FIQs' sources have nothing to end.
void end(uint64_t token) {
  auto interrupt = static_cast<unsigned>(token);
  if (!interrupt) {
    return;
  }

  auto before = stateOf(interrupt).fetch_and(static_cast<uint8_t>(~kLineInService),
                                             std::memory_order_seq_cst);
  if (!(before & kLineMasked)) {
    open(interrupt);
  }
}

// Every device's line is serviced at kDevice or above, and which one is up is not known until it is
// taken, so a level from there up holds them all until it falls below.
bool hold(TrapFrame &frame, Irql, bool fast) {
  if (fast) {
    return true;
  }

  frame.spsr |= kIrqMask;
  currentPcb()->interruptsHeld |= kHeldWired;
  return false;
}

void release(Irql level, uint64_t &daif) {
  auto &block = *currentPcb();
  if ((block.interruptsHeld & kHeldWired) && (level < Irql::kDevice)) {
    block.interruptsHeld &= ~kHeldWired;
    daif &= ~kIrqMask;
  }

  if (level < Irql::kTimer) {
    for (const auto &timer : kTimers) {
      if (block.interruptsHeld & timer.held) {
        block.interruptsHeld &= ~timer.held;
        writeTimer(timer.interrupt, readTimer(timer.interrupt) & ~kTimerMasked);
      }
    }
  }

  // Raised again, since what raised it the first time has been cleared.
  if (block.interruptsHeld & kHeldSoftware) {
    auto waiting = block.softwareInterrupts.load(std::memory_order_relaxed);
    if (waiting & takenAt(level)) {
      signal(block.apicId);
    }
    if (!(waiting & ~takenAt(level))) {
      block.interruptsHeld &= ~kHeldSoftware;
    }
  }
}

void initializeProcessor() {
  uint64_t control;
  asm volatile("mrs %0, " COUNTER_CONTROL : "=r"(control));
  asm volatile("msr " COUNTER_CONTROL ", %0" ::"r"(control & ~kCounterInterrupt));
  asm volatile("mrs %0, " SHARED_COUNTER_CONTROL : "=r"(control));
  asm volatile("msr " SHARED_COUNTER_CONTROL ", %0" ::"r"(control & ~kSharedCounterInterrupt));

  writeTimer(kVirtualTimer, kTimerMasked);
  writeTimer(kPhysicalTimer, kTimerMasked);

  // Whatever the boot loader left pending.
  asm volatile("msr " IPI_STATUS ", %0\n"
               "isb" ::"r"(uint64_t{1}));
}

constexpr InterruptController Controller = {
    .initializeProcessor = initializeProcessor,
    .enable = enable,
    .configure = configure,
    .mask = mask,
    .unmask = unmask,
    .route = route,
    .setPending = setPending,
    .send = send,
    .sendOthers = sendOthers,
    .hold = hold,
    .release = release,
    .acknowledge = acknowledge,
    .end = end,
};
} // namespace

void initializeAic(const boot::MemoryRange &registers, const boot::MemoryRange &event) {
  Registers = mapDeviceRegisters(registers.start, registers.size);
  Event = reinterpret_cast<volatile uint32_t *>(mapDeviceRegisters(event.start, event.size));

  LinesPerDie = linesOf(readRegister(kInformation));
  auto dies = diesOf(readRegister(kInformation)) + 1;
  auto most = linesOf(readRegister(kLimits));

  auto bits = most / 8;
  Raise = kLineRegisters + most * sizeof(uint32_t);
  Withdraw = Raise + bits;
  Mask = Withdraw + bits;
  Unmask = Mask + bits;
  DieStride = most * sizeof(uint32_t) + kBitSets * bits;
  if (!LinesPerDie || (LinesPerDie > most) ||
      (kLineRegisters + dies * DieStride > registers.size)) {
    panic("The interrupt controller describes itself as no AIC2 does");
  }

  auto lines = dies * LinesPerDie;
  Lines = new std::atomic<uint8_t>[lines];
  for (unsigned line = 0; line < lines; ++line) {
    Lines[line].store(kLineMasked, std::memory_order_relaxed);
  }
  for (unsigned die = 0; die < dies; ++die) {
    for (unsigned line = 0; line < LinesPerDie; line += 32) {
      auto offset = die * DieStride + line / 8;
      writeRegister(Mask + offset, ~0u);
      writeRegister(Withdraw + offset, ~0u);
    }
  }
  writeRegister(kConfiguration, readRegister(kConfiguration) | kConfigurationEnable);

  installInterruptController(Controller, kSharedInterruptBase + lines);
  initializeProcessorInterrupts();

  DbgPrintf("AIC2 at %lx, %u interrupt lines", registers.start, wiredInterruptLineCount());
}
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Local and I/O APIC
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <kernel/kernel.h>
#include <vector>

namespace desktop::kernel {
enum class ApicDeliveryMode {
  kFixed = 0,
  kLowestPriority = 1,
  kSmi = 2,
  kNmi = 4,
  kInit = 5,
  kExtInt = 6,
  kStartUp = 6
};

enum class ApicRegister {
  kLocalApicId = 0x20,
  kLocalApicVersion = 0x30,

  // The upper nibble of the protection level this processor is at, which on this architecture is
  // the same register cr8 writes.
  kTaskPriority = 0x80,

  // What the controller could not do, latched. It is updated by a write of any value and read back
  // afterwards, so a read alone reports the state as of the last write rather than now.
  kErrorStatus = 0x280,

  kSpuriousInterruptVector = 0xf0,

  // Eight consecutive 32-bit words, one bit per vector, holding what the controller has delivered
  // and is waiting to be told the end of. Read at kInService + word * 0x10.
  kInService = 0x100,

  // Eight words like kInService, holding what has been raised and not yet delivered. Delivery
  // depends on IF and processor priority (both task priority and in-service interrupts).
  kInterruptRequest = 0x200,

  kLvtCmci = 0x2f0,
  kIcrLow = 0x300,
  kIcrHigh = 0x310,
  kLvtTimer = 0x320,
  kLvtThermal = 0x330,
  kLvtPerformanceCounter = 0x340,
  kLvtLint0 = 0x350,
  kLvtLint1 = 0x360,
  kLvtError = 0x370,
  kInitialCount = 0x380,
  kCurrentCount = 0x390,
  kDivideConfiguration = 0x3e0
};

// Bit 16 of a local vector table entry, which stops it delivering anything.
constexpr uint32_t kLvtMasked = 0x10000;

// Bit 8 of the spurious interrupt vector register, which is what makes the controller deliver at
// all -- including through every local vector table entry.
constexpr uint32_t kApicEnabled = 0x100;

enum class IrqTriggerMode { kEdge = 0, kLevel = 1 };

struct IoApic {
  volatile uint32_t *address;
  uint_fast32_t irqBase;
};

constexpr uint8_t kDpcVector = 0x20;
constexpr uint8_t kSchedulerVector = 0x21;
constexpr uint8_t kIrq0Vector = 0x30;
constexpr uint8_t kTimerVector = 0xd0;
constexpr uint8_t kIpiVector = 0xe0;

// How many lines this port has, which is how many stubs kernel.S carries and how many gates
// init.cpp installs: vectors 0x30 through 0x7f, in step. The first kWiredLineCount of them are
// redirection entries in an IO APIC, numbered by global system interrupt so that a line the
// firmware described as GSI 20 is line 20 here; the rest are the vectors a PCI function writes a
// message to, which are not wired to anything and are handed out rather than named.
//
// Forty-eight wired lines is two IO APICs with twenty-four inputs each, which is as many as the
// machines this runs on have. A line past that cannot be represented, and asking for one fails
// rather than quietly landing on a message vector somebody else was given.
constexpr unsigned kWiredLineCount = 48;
constexpr unsigned kInterruptLineCount = 80;

// Where the controller reports an interrupt it accepted but could no longer name a source for.
// Handled, and separate from the vectors above, so that one says nothing about a device.
constexpr uint8_t kSpuriousVector = 0xff;

// Where a message signalled interrupt is written. The local controller's own address, which is
// fixed by the architecture and is not the same thing as the controller's register window.
constexpr uint64_t kLocalInterruptBase = 0xfee00000;

// The protection level a vector is serviced at, which the architecture decides rather than this
// kernel: the task priority register holds a vector's upper nibble while it is being handled, so a
// device given vector 0x40 is serviced at level four and nothing can ask for otherwise.
constexpr Irql irqlForVector(unsigned vector) { return static_cast<Irql>(vector >> 4); }

uint32_t readApicRegister(ApicRegister reg);
void sendIpi(uint8_t vector, uint8_t apicId = currentPcb()->apicId,
             ApicDeliveryMode mode = ApicDeliveryMode::kFixed);

void sendIpiToAll(uint8_t vector);
void sendNmi();
// Arms this processor's local timer to fire the given number of microseconds from now.
void setApicTimer(uint64_t microseconds);
// Stops this processor's local timer, leaving it armed for nothing.
void stopApicTimer();
void writeApicRegister(ApicRegister reg, uint32_t value);
void writeIoApicIrq(int irq, bool activeHigh = true, IrqTriggerMode mode = IrqTriggerMode::kEdge);

// Stops and restarts delivery of one line, leaving everything else about its redirection entry as
// it was, and what that entry says now.
void maskIoApicIrq(int irq, bool masked);
uint32_t readIoApicIrq(int irq);

extern volatile uint32_t *ApicBase;
extern uint32_t ApicCyclesInOneMillisecond;
extern std::vector<IoApic> IoApics;
} // namespace desktop::kernel

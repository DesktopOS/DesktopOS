/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Local and I/O APIC
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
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

// The local APIC's registers, by their offset in the xAPIC register window. In x2APIC mode the same
// register is MSR 0x800 plus the offset divided by 16, and the command register's two halves are
// one 64-bit MSR (see sendIpi); kIcrHigh exists only in the window.
enum class ApicRegister {
  // The ID in bits 31:24 in xAPIC mode, and the whole register in x2APIC mode; localApicId reads
  // it either way.
  kLocalApicId = 0x20,
  kLocalApicVersion = 0x30,

  // The upper nibble of this processor's protection level; the same register cr8 accesses.
  kTaskPriority = 0x80,

  // Latched errors. Updated by writing any value, so a read reports the state as of the last write.
  kErrorStatus = 0x280,

  kSpuriousInterruptVector = 0xf0,

  // Eight 32-bit words, one bit per vector, for interrupts delivered and awaiting end-of-interrupt.
  // Read at kInService + word * 0x10.
  kInService = 0x100,

  // Eight words like kInService, for interrupts raised but not yet delivered. Delivery depends on
  // IF and processor priority (task priority and in-service interrupts).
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

// Bit 16 of a local vector table entry, which masks it.
constexpr uint32_t kLvtMasked = 0x10000;

// Bit 8 of the spurious interrupt vector register, which enables the controller, including every
// local vector table entry.
constexpr uint32_t kApicEnabled = 0x100;

enum class IrqTriggerMode { kEdge = 0, kLevel = 1 };

// What an IOMMU that remaps an I/O APIC's interrupts does for it: a redirection entry then names an
// entry of the unit's table, which holds the vector and processor, rather than those themselves.
class IoApicRemapper {
public:
  // Has the entry for `line` deliver `vector` to the boot processor, signalled as `level` says, and
  // returns its index. The line is masked meanwhile. Throws OutOfMemoryException if the table is
  // full.
  virtual unsigned route(unsigned line, uint8_t vector, bool level) = 0;

protected:
  ~IoApicRemapper() = default;
};

struct IoApic {
  volatile uint32_t *address;
  uint_fast32_t irqBase;

  // The ID firmware's tables name it by.
  uint8_t id;

  // Null while its interrupts go to the processors as its entries say.
  IoApicRemapper *remapper = nullptr;
};

constexpr uint8_t kDpcVector = 0x20;
constexpr uint8_t kSchedulerVector = 0x21;

// Tells a processor running a guest that interrupts are posted to it (PostedInterrupts), which the
// processor takes without this one reaching the kernel. One that arrives once the guest has left
// does, and only ends.
constexpr uint8_t kGuestVector = 0x22;
constexpr uint8_t kIrq0Vector = 0x30;
constexpr uint8_t kTimerVector = 0xd0;
constexpr uint8_t kIpiVector = 0xe0;

// Asks a processor to stop where it is for a suspend; see arch/x86_64/sleep.cpp. Serviced at the
// same level as kIpiVector, which the stopped processor keeps answering by polling.
constexpr uint8_t kSleepVector = 0xe1;

// Number of interrupt lines on this port, which is also how many stubs kernel.S has and how many
// gates init.cpp installs: vectors 0x30 through 0x7f. The first kWiredLineCount are I/O APIC
// redirection entries, numbered by global system interrupt (GSI 20 is line 20). The rest are MSI
// vectors, which are not wired and are allocated rather than named.
//
// 48 wired lines covers two I/O APICs with 24 inputs each, as many as our machines have. Lines
// beyond that cannot be represented, and requesting one fails rather than landing on a message
// vector already given to someone else.
constexpr unsigned kWiredLineCount = 48;
constexpr unsigned kInterruptLineCount = 80;

// The vector the controller uses for an interrupt it accepted but can no longer attribute to a
// source. Handled separately from the vectors above, since it says nothing about any device.
constexpr uint8_t kSpuriousVector = 0xff;

// The address MSIs are written to: the local APIC's architecturally fixed address, distinct from
// its register window.
constexpr uint64_t kLocalInterruptBase = 0xfee00000;

// The protection level a vector is serviced at, fixed by the architecture: the TPR holds the
// vector's upper nibble while it is handled, so vector 0x40 is serviced at level four.
constexpr Irql irqlForVector(unsigned vector) { return static_cast<Irql>(vector >> 4); }

// Whether the local APICs are in x2APIC mode, reached through MSRs rather than the register window
// at 0xfee00000. Decided once on the boot processor by selectApicMode, and the same on every
// processor. Read by the interrupt stubs in kernel.S, which end each interrupt.
extern bool X2ApicMode;

// Chooses the boot processor's local APIC mode before anything reads its registers: x2APIC if
// firmware already enabled it, which leaves no way back short of disabling the controller, or if
// the processor supports it and the command line does not say `x2apic=0`. Otherwise xAPIC.
void selectApicMode();

// Puts this processor's local APIC in the mode selectApicMode chose. Every processor calls it
// before touching its APIC, at boot and on waking, since a processor that lost power comes back in
// xAPIC mode.
void enterApicMode();

// This processor's local APIC ID: eight bits in xAPIC mode, 32 in x2APIC mode.
uint32_t localApicId();

uint32_t readApicRegister(ApicRegister reg);
void sendIpi(uint8_t vector, uint32_t apicId = static_cast<uint32_t>(currentPcb()->apicId),
             ApicDeliveryMode mode = ApicDeliveryMode::kFixed);

void sendIpiToAll(uint8_t vector);

// Interrupts this processor with `vector`, with interrupts already disabled, which keeps the wait
// for the command register and the write to it together as sendIpi's level does.
void sendSelfIpi(uint8_t vector);

// ipiCall for only the processors in `targets`, a mask of processor numbers, which may include this
// one. Waits for each to finish; an empty mask does nothing. For work only some processors need,
// since every interrupt wakes a processor that may be idle in a deep state.
void ipiCallProcessors(uint64_t targets, IpiFunction function, void *context = nullptr);
void sendNmi();
// Arms this processor's local timer to fire the given number of microseconds from now.
void setApicTimer(uint64_t microseconds);

// The highest local APIC ID a device interrupt can be sent to: an I/O APIC redirection entry and an
// MSI address carry eight bits of destination, in either mode, unless an IOMMU remaps them.
constexpr uint32_t kHighestInterruptDestination = 0xff;
// Stops this processor's local timer, leaving it armed for nothing.
void stopApicTimer();

// Writes a register other than kIcrLow and kIcrHigh, which only sendIpi and its relatives write.
void writeApicRegister(ApicRegister reg, uint32_t value);
void writeIoApicIrq(int irq, bool activeHigh = true, IrqTriggerMode mode = IrqTriggerMode::kEdge);

// Has the I/O APIC firmware names `id` raise its interrupts through `remapper` from here on,
// rewriting the entries of the lines already set up and masking the rest. For an IOMMU's driver,
// once the unit remaps, at boot.
void remapIoApic(uint8_t id, IoApicRemapper &remapper);

// Masks or unmasks one line, leaving the rest of its redirection entry unchanged; and reads the
// current entry.
void maskIoApicIrq(int irq, bool masked);
uint32_t readIoApicIrq(int irq);

// Records every I/O APIC redirection entry, and writes them back after waking from suspend reset
// the controllers. See arch/x86_64/sleep.cpp.
void saveIoApics();
void restoreIoApics();

// Masks every line saveIoApics recorded except `keep`, for suspending to idle, which only the kept
// lines may end; restoreIoApics puts them back.
void maskIoApicsExcept(const uint32_t *keep, size_t count);

extern volatile uint32_t *ApicBase;
extern uint64_t ApicTimerHertz;
extern std::vector<IoApic> IoApics;
} // namespace desktop::kernel

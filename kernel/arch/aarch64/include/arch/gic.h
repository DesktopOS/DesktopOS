/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Generic interrupt controller
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/types.h>
#include <kernel/memory.h>
#include <kernel/processor.h>

namespace desktop::kernel {
// GIC interrupt IDs. The first sixteen are software-generated (used between processors), the next
// sixteen are private per-processor interrupts (where the timers arrive), and 32 up are shared
// peripherals.
constexpr unsigned kSoftwareInterruptCount = 16;

// Software-generated interrupts the kernel uses: one makes a processor re-examine what it should
// run, one makes it run its DPCs. The counterparts of the x86-64 scheduler and DPC vectors, with
// priorities from the same levels.
constexpr unsigned kSchedulerInterrupt = 0;
constexpr unsigned kDpcInterrupt = 1;

// A processor asking every other processor to run something. At Irql::kIpi, above those two and
// below the timer, as on x86-64.
constexpr unsigned kIpiInterrupt = 2;

// A panic telling every other processor to stop writing to the console.
constexpr unsigned kHaltInterrupt = 3;
constexpr unsigned kPrivateInterruptBase = 16;
constexpr unsigned kSharedInterruptBase = 32;

// Number of interrupts the kernel dispatches. Shared interrupts on the virt board run to 32 plus
// the number of virtio-mmio slots, then through the 64 lines a GICv2m frame raises messages on, so
// this covers everything that machine can raise.
constexpr unsigned kInterruptCount = 144;

// An ITS delivers messages as LPIs, a separate number space, so they are translated into logical
// lines above everything the distributor can raise. This keeps PCI and driver code unaware of the
// ITS. A GICv2m frame needs none of this: it raises an ordinary shared interrupt, whose number is
// its logical line.
constexpr unsigned kMessageInterruptCount = 32;
constexpr unsigned kMessageInterruptBase = kInterruptCount;
constexpr unsigned kLogicalInterruptCount = kInterruptCount + kMessageInterruptCount;
constexpr unsigned kLpiBase = 8192;

// Converts an Irql to a GIC priority. The GIC's scale is inverted (lower numbers are more
// important), and ICC_PMR_EL1 masks everything numerically greater than or equal to it, so raising
// the protection level lowers the mask. This is the only place that inversion is expressed.
//
// Only the top four bits are used. GICv3 implements at least five (QEMU implements five), so steps
// of 16 are always distinguishable.
constexpr uint8_t priorityForIrql(Irql irql) {
  return static_cast<uint8_t>((static_cast<unsigned>(Irql::kHigh) - static_cast<unsigned>(irql))
                              << 4);
}

static_assert(priorityForIrql(Irql::kNormal) == 0xf0);
static_assert(priorityForIrql(Irql::kHigh) == 0x00);
static_assert(priorityForIrql(Irql::kTimer) < priorityForIrql(Irql::kSync));

// Sets up the CPU interface's priority mask, which Irql is built on. Called from
// initializeExceptionHandling, since it must be correct before the first lock and long before the
// devicetree provides the addresses the rest of the controller needs.
void initializeInterruptProtection();

// Initializes the controller at the addresses the devicetree gives: the distributor, shared by
// every processor, and the redistributor region, one frame per processor.
void initializeInterruptController(physaddr_t distributor, physaddr_t redistributor);

// What a board's message interrupt controller provides to the rest of the kernel. A board has at
// most one, and the kind does not matter above this struct: an ITS turns a device's write into an
// LPI, a GICv2m frame turns it into a shared interrupt, and either way a driver gets a line to
// handle and an address and value to write.
//
// `target` delivers the line to a processor, given by its affinity. A shared interrupt is routed by
// the distributor, so a GICv2m frame has nothing to do for it; the ITS moves the LPI to that
// processor's collection.
//
// `doorbell` is the page every address `target` gives lies in: the frame's own page, or the ITS's
// translation register's.
struct MessageInterruptController {
  bool (*allocate)(uint32_t requester, unsigned &line);
  void (*release)(uint32_t requester, unsigned line);
  bool (*target)(uint32_t requester, unsigned line, uint64_t affinity, uint64_t &address,
                 uint32_t &data);
  physaddr_t (*doorbell)();
};

void installMessageInterruptController(const MessageInterruptController &controller);

// The page devices write their message interrupts into, or zero on a board without message
// interrupts. A message is a write like any other to an IOMMU in front of the device, so the IOMMU
// maps this page into every translated device's tables at its own address.
physaddr_t messageInterruptDoorbell();

// Builds the ITS tables the firmware describes and connects its LPIs to the logical message lines
// above. On failure, message interrupts are unavailable but wired interrupts still work.
bool initializeMessageInterruptController(physaddr_t registers, physaddr_t redistributors,
                                          uint32_t requesterBase, uint32_t deviceBase,
                                          uint32_t requesterCount, uint32_t requesterMask);

// The other kind, and the only one available to a guest whose GIC is the host's: a register frame
// devices write an interrupt number into. False if the frame describes no usable range; wired
// interrupts still work.
bool initializeV2mMessageInterrupts(physaddr_t registers);

// The per-processor part of the controller: this processor's redistributor and CPU interface.
// Called by the boot processor from the function above, and by each processor the kernel starts.
void initializeProcessorInterrupts();

// Unmasks an interrupt with the priority for the level it is serviced at. Handlers are attached
// separately, through installInterruptHandler.
void enableInterrupt(unsigned interrupt, Irql irql);

// Raises a software-generated interrupt on the processor with the given affinity, or on this one.
//
// Does not use the routing mode bit (bit 40), which means every processor except this one, so using
// it to interrupt oneself silently goes nowhere.
void sendInterrupt(uint64_t affinity, unsigned interrupt);
void sendSelfInterrupt(unsigned interrupt);

// Raises a shared interrupt from software, the only way to deliver one on an unwired line. Only for
// the interrupt object's self test.
void setInterruptPending(unsigned interrupt);

// This processor's affinity from MPIDR_EL1: how targets are named above, and where shared
// interrupts are routed.
inline uint64_t readAffinity() {
  uint64_t mpidr;
  asm volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
  return mpidr & 0xff00ffffff;
}

struct TrapFrame;

// Services every pending interrupt and returns whether one asked this processor to switch threads.
// The caller must do the switch, since it means returning on a different stack.
uint64_t dispatchInterrupt(TrapFrame *frame);

// The IPI handler, in processor.cpp next to the code that raises it.
void runInterprocessorCalls();
} // namespace desktop::kernel

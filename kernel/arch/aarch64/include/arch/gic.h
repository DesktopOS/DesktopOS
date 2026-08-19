/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
// Interrupt identifiers, as the GIC numbers them. The first sixteen are software generated and are
// what one processor interrupts another with; the next sixteen are private to a processor and are
// where the timers arrive; everything from 32 up is a shared peripheral.
constexpr unsigned kSoftwareInterruptCount = 16;
constexpr unsigned kPrivateInterruptBase = 16;
constexpr unsigned kSharedInterruptBase = 32;

// How many the kernel will dispatch. Shared interrupts on the virt board run to 32 plus the number
// of virtio-mmio slots, so this covers the whole of what that machine can raise.
constexpr unsigned kInterruptCount = 96;

// The GIC's own priority scale, from an Irql. Priorities run the other way round from interrupt
// protection levels -- in the GIC a lower number is a more important interrupt -- and ICC_PMR_EL1
// masks everything whose priority is numerically greater than or equal to it. So raising the
// protection level lowers the mask, and this is the one place that inversion is expressed.
//
// Only the top four bits are used. GICv3 implements at least five, and QEMU implements five, so a
// step of 16 is always a step the hardware can tell apart.
constexpr uint8_t priorityForIrql(Irql irql) {
  return static_cast<uint8_t>((static_cast<unsigned>(Irql::kHigh) - static_cast<unsigned>(irql))
                              << 4);
}

static_assert(priorityForIrql(Irql::kNormal) == 0xf0);
static_assert(priorityForIrql(Irql::kHigh) == 0x00);
static_assert(priorityForIrql(Irql::kTimer) < priorityForIrql(Irql::kSync));

// Where the machine found the controller. The distributor is shared by every processor and the
// redistributors are one frame per processor, both named by the board's devicetree rather than
// assumed.
// The CPU interface's priority mask, which Irql is. Called from initializeExceptionHandling,
// because it has to be right before the first lock and long before the devicetree has been read for
// the addresses the rest of the controller needs.
void initializeInterruptProtection();

void initializeInterruptController(physaddr_t distributor, physaddr_t redistributor);

// Unmasks an interrupt and gives it the priority that goes with the protection level it is to be
// serviced at. Handlers are attached separately, through installInterruptHandler.
void enableInterrupt(unsigned interrupt, Irql irql);

// Raises a software generated interrupt on this processor. The only way to see the controller work
// before there is a device wired to it.
void sendSelfInterrupt(unsigned interrupt);

struct TrapFrame;
void dispatchInterrupt(TrapFrame *frame);
} // namespace desktop::kernel

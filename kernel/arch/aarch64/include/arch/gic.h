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
#include <kernel/boot.h>
#include <kernel/memory.h>
#include <kernel/processor.h>

// GICv3, the controller of QEMU's virt board, behind <arch/interrupt_controller.h>. Its interrupt
// IDs are the kernel's interrupt numbers, but for the LPIs an ITS raises.
namespace desktop::kernel {
// The first LPI, a number space of its own. An ITS delivers messages as these, and the driver
// translates them into the lines after the controller's own.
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

// Makes the GIC at the addresses the devicetree gives the board's interrupt controller: the
// distributor, shared by every processor, and the redistributor region, one frame per processor.
void initializeGic(const boot::MemoryRange &distributor, const boot::MemoryRange &redistributors);

// Builds the ITS tables the firmware describes and connects its LPIs to the message lines. On
// failure, message interrupts are unavailable but wired interrupts still work.
bool initializeIts(const boot::MemoryRange &registers, const boot::MemoryRange &redistributors,
                   uint32_t requesterBase, uint32_t deviceBase, uint32_t requesterCount,
                   uint32_t requesterMask);

// The other kind of message interrupt, and the only one available to a guest whose GIC is the
// host's: a register frame devices write an interrupt number into, which raises that wired line.
// False if the frame describes no usable range; wired interrupts still work.
bool initializeV2m(const boot::MemoryRange &registers);
} // namespace desktop::kernel

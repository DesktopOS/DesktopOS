/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple interrupt controller
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <kernel/boot.h>

namespace desktop::kernel {
// Makes the AIC2 whose registers these are the board's interrupt controller: its own, and the one
// register events are read from. For an M1 Pro and the Apple chips after it with the same
// controller; see kernel/arch/aarch64/README.md#apples-interrupt-controller.
void initializeAic(const boot::MemoryRange &registers, const boot::MemoryRange &event);

// The message interrupts of a Mac's PCIe devices, which raise `count` of the controller's own lines
// from `first`. False if the lines are none of the controller's; wired interrupts still work.
bool initializePortMessages(unsigned first, unsigned count);
} // namespace desktop::kernel

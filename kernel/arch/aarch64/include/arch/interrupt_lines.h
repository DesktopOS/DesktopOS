/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interrupt numbers
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

namespace desktop::kernel {
// Interrupt numbers, which mean the same kind of interrupt whatever the controller. The first
// sixteen are software's, which processors raise on each other; the next sixteen are private to
// each processor, where the timers arrive; and from 32 up to wiredInterruptLineCount() are the
// lines devices are wired to. Message interrupts that are not wired lines follow those, so that PCI
// and driver code need not know how the controller numbers them.
constexpr unsigned kSoftwareInterruptCount = 16;
constexpr unsigned kPrivateInterruptBase = 16;
constexpr unsigned kSharedInterruptBase = 32;
constexpr unsigned kMessageInterruptCount = 32;
} // namespace desktop::kernel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interrupt numbers
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/interrupt_lines.h>

namespace desktop::kernel {
// Message interrupts that are not wired lines follow those, whose numbers go up to
// wiredInterruptLineCount(), so that PCI and driver code need not know how the controller numbers
// them.
constexpr unsigned kMessageInterruptCount = 32;
} // namespace desktop::kernel

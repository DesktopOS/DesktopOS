/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interrupt numbers of an ARM machine
 *   Desktop Common Component
 **********************************************************/
#pragma once

namespace desktop {
// Interrupt numbers, which mean the same kind of interrupt whatever the controller. The first
// sixteen are software's, which processors raise on each other; the next sixteen are private to
// each processor, where the timers arrive; and those from 32 up are the lines devices are wired to.
// A device's interrupt has this number wherever it is named, in the kernel and outside it.
constexpr unsigned kSoftwareInterruptCount = 16;
constexpr unsigned kPrivateInterruptBase = 16;
constexpr unsigned kSharedInterruptBase = 32;
} // namespace desktop

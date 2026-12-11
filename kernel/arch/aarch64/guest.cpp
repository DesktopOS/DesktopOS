/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guests
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/guest.h>

// The kernel runs at EL1, below the level that could run a guest, so guestCreate answers that there
// are none and nothing reaches the rest.
namespace desktop::kernel {
bool guestsSupported() { return false; }

VcpuRef Vcpu::create(const GuestRef &, uint32_t) { return nullptr; }

uint64_t Vcpu::kernelBytes() { return 0; }
} // namespace desktop::kernel

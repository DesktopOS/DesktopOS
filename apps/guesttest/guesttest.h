/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guest test
 *   Desktop Test Suite
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <stdint.h>

namespace desktop::guest_test {

// Has TestService create a guest that this process pays for, as a monitor is given one by the
// service that may create them. The error is guestCreate's, or that of reaching the service.
SystemCallError createGuest(GuestHandle &guest, VmarHandle &memory);

// Whether QEMU emulates this processor. It has bugs that a guest can set off, which end QEMU or
// leave it hung (kernel/guests.md#testing).
bool isEmulated();

// Runs `guests` guests of random code, from seed `seed` on, each of their processors until it has
// returned to the monitor `steps` times. Returns how many answers were wrong (random.cpp).
int runRandomGuests(uint64_t seed, uint64_t guests, uint64_t steps);
} // namespace desktop::guest_test

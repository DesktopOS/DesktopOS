/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   lwIP's timeouts
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <base/clock.h>

// lwIP's timeouts, kept by the service rather than by lwIP (LWIP_TIMERS_CUSTOM in lwipopts.h) so
// that a cyclic timer with nothing to count down does not run: lwIP's own list runs MLD's every
// 100 ms whether or not a report is pending. Which timers run when is in
// services/network.md#the-network-service, under Timers.

namespace desktop::network {

// Runs every timeout due by `now`, earliest first.
void runTimeouts(base::Deadline now);

// When the next timeout is due, or kForever if none is, after starting the cyclic timers lwIP has
// work for and stopping the rest. Each start is an interval from `now`.
//
// Whether a timer has work changes only inside lwIP, and every call into lwIP is followed by a poke
// of the stack's timer task (Stack::poke), which calls this before it sleeps.
base::Deadline nextTimeout(base::Deadline now);

// How many times a TCP connection has had to send again because no acknowledgment came in time.
// lwIP counts its fast retransmissions, but not these.
uint64_t tcpTimeouts();
} // namespace desktop::network

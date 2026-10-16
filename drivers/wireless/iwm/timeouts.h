/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   iwm's transmit timeouts
 *   Desktop Drivers
 **********************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

struct device;

// Has the iwm softc `self` log what its hardware and firmware were doing whenever a transmit queue
// times out, before iwm restarts them. Needs the kernel lock.
void iwm_watch_timeouts(struct device *self);

#ifdef __cplusplus
}
#endif

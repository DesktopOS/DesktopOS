/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Giving iwm the access point's beacon timing before it associates
 *   Desktop Drivers
 **********************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

struct device;

// Has the iwm softc `self` start each association knowing the access point's DTIM period, from
// the last beacon heard, or else assuming one. Needs the kernel lock.
void iwm_carry_beacon_timing(struct device *self);

#ifdef __cplusplus
}
#endif

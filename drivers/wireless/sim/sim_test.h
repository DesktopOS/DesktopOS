/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The simulated medium's checks
 *   Desktop Drivers
 **********************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Runs every check, taking the kernel lock itself, and returns how many failed. Each failure is
// logged. Needs bsd_init first.
int sim_test(void);

#ifdef __cplusplus
}
#endif

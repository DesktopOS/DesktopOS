/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   OpenBSD compatibility layer: its checks
 *   Desktop Drivers
 **********************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Runs every check, taking the kernel lock itself, and returns how many failed. Each failure is
// logged. Needs bsd_init first.
int bsd_layer_test(void);

#ifdef __cplusplus
}
#endif

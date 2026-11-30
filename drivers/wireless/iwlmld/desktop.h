/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Iwlmld's program reaches of its driver
 *   Desktop Drivers
 **********************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

struct device;

// Whether the platform's radio kill switch holds the radio off, as the driver last read it. Needs
// the kernel lock.
int iwlmld_radio_killed(struct device *self);

#ifdef __cplusplus
}
#endif

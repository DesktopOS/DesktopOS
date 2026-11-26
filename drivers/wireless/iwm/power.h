/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   iwm saving power with its access point
 *   Desktop Drivers
 **********************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

struct device;

// Has the iwm softc `self`, once each association's link is up, turn on power management with
// the access point (`power_save`) and beacon filtering (`filter_beacons`), and beacon abort when
// both are on. Call after the wireless layer attaches the interface; needs the kernel lock.
void iwm_save_power(struct device *self, int power_save, int filter_beacons);

#ifdef __cplusplus
}
#endif

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Ending iwm's firmware scan
 *   Desktop Drivers
 **********************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

struct ifnet;

// Ends the scan iwm's firmware is running, for bsd_wlan_set_end_scan. Can sleep.
int iwm_end_scan(struct ifnet *interface);

#ifdef __cplusplus
}
#endif

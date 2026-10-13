/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Keeping iwm's firmware on channel once associated
 *   Desktop Drivers
 **********************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

struct device;

// Has the iwm softc `self` hold its firmware on the access point's channel for a while after each
// association, until it has followed the access point's beacons. Needs the kernel lock.
void iwm_protect_association(struct device *self);

#ifdef __cplusplus
}
#endif

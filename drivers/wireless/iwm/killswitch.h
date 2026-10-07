/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   iwm's radio kill switch
 *   Desktop Drivers
 **********************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

struct device;

// Whether the platform's radio kill switch holds the radio of the iwm softc `self` off, as iwm
// last read it. Needs the kernel lock.
int iwm_radio_killed(struct device *self);

#ifdef __cplusplus
}
#endif

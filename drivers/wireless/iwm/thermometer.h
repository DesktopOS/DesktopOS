/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Iwm's temperature
 *   Desktop Drivers
 **********************************************************/
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

struct ifnet;

// Has the firmware measure the card's temperature, as wireless::Thermometer::Measure describes.
int iwm_measure_temperature(struct ifnet *interface, int *celsius);

#ifdef __cplusplus
}
#endif

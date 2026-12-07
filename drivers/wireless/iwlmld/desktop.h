/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Iwlmld's program reaches of its driver
 *   Desktop Drivers
 **********************************************************/
#pragma once

// In C, the OpenBSD layer's headers, which if_iwx.c includes first, define the integer types.
#ifdef __cplusplus
#include <cstdint>

extern "C" {
#endif

struct device;
struct ifnet;

// Whether the driver offers 802.11ax. Set before it attaches.
extern int iwlmld_he;

// Whether the platform's radio kill switch holds the radio off, as the driver last read it. Needs
// the kernel lock.
int iwlmld_radio_killed(struct device *self);

// Ends the scan the firmware is running, for bsd_wlan_set_end_scan. Can sleep.
int iwlmld_end_scan(struct ifnet *interface);

// Has the firmware measure the card's temperature, as wireless::Thermometer::Measure describes.
int iwlmld_measure_temperature(struct ifnet *interface, int *celsius);

#define IWLMLD_SAR_CHAINS 2
#define IWLMLD_SAR_SUBBANDS 11
#define IWLMLD_GEO_PROFILES 8
#define IWLMLD_GEO_BANDS 3

// The transmit power limits the machine's maker set in its UEFI variables, as Linux's iwlwifi reads
// them: sar.cpp decodes them and the driver sends them. All in 1/8 dBm.
struct iwlmld_sar {
  // UefiCnvWlanWRDS, SAR profile 1, for chains A and B by subband. Zero when the variable is
  // absent, malformed or disabled, when nothing limits the power but the firmware's own tables.
  int limited;
  uint8_t limits[IWLMLD_SAR_CHAINS][IWLMLD_SAR_SUBBANDS];

  // UefiCnvWlanWGDS, the geographic profiles: for each band a maximum and offsets for chains A and
  // B. Zero profiles when the variable is absent or malformed.
  uint8_t geo_revision;
  uint8_t geo_profiles;
  struct {
    uint8_t max_tx_power;
    uint8_t chain_a;
    uint8_t chain_b;
  } geo[IWLMLD_GEO_PROFILES][IWLMLD_GEO_BANDS];
};

// The limits, read before the driver attached and unchanged after.
const struct iwlmld_sar *iwlmld_platform_sar(void);

#ifdef __cplusplus
}
#endif

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel's UEFI SAR tables
 *   Desktop Drivers
 **********************************************************/
#include "sar.h"

#include <cstring>

// The layouts are Linux's (drivers/net/wireless/intel/iwlwifi/fw/uefi.h), all packed:
//
//   WRDS revision 2: u8 revision; u32 mode; then four chains of 11 subband limits. Bit 0 of mode
//   enables the table. Linux uses the first two chains.
//
//   WGDS revision 3: u8 revision; u8 profiles; then eight profiles of three bands, each a maximum
//   and the offsets for chains A and B. Linux uses the first `profiles`, from three to eight.
namespace desktop::iwlmld {
namespace {
constexpr uint8_t kSarRevision = 2;
constexpr size_t kSarChainsStored = 4;
constexpr size_t kSarSize = 1 + 4 + kSarChainsStored * IWLMLD_SAR_SUBBANDS;

constexpr uint8_t kGeoRevision = 3;
constexpr uint8_t kGeoMinimumProfiles = 3;
constexpr size_t kGeoSize = 2 + IWLMLD_GEO_PROFILES * IWLMLD_GEO_BANDS * 3;
} // namespace

const char *readSarTable(const uint8_t *value, size_t size, iwlmld_sar &sar) {
  sar.limited = 0;
  if (size < kSarSize) {
    return "it is too short";
  }
  if (value[0] != kSarRevision) {
    return "its revision is not 2";
  }

  uint32_t mode = uint32_t{value[1]} | (uint32_t{value[2]} << 8) | (uint32_t{value[3]} << 16) |
                  (uint32_t{value[4]} << 24);
  if (!(mode & 1)) {
    return nullptr;
  }
  memcpy(sar.limits, value + 5, sizeof(sar.limits));
  sar.limited = 1;
  return nullptr;
}

const char *readGeoTable(const uint8_t *value, size_t size, iwlmld_sar &sar) {
  sar.geo_profiles = 0;
  if (size < kGeoSize) {
    return "it is too short";
  }
  if (value[0] != kGeoRevision) {
    return "its revision is not 3";
  }
  if (value[1] < kGeoMinimumProfiles || value[1] > IWLMLD_GEO_PROFILES) {
    return "it does not have three to eight profiles";
  }

  sar.geo_revision = value[0];
  sar.geo_profiles = value[1];
  auto *band = value + 2;
  for (auto &profile : sar.geo) {
    for (auto &entry : profile) {
      entry.max_tx_power = band[0];
      entry.chain_a = band[1];
      entry.chain_b = band[2];
      band += 3;
    }
  }
  return nullptr;
}
} // namespace desktop::iwlmld

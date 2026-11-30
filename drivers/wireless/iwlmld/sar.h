/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel's UEFI SAR tables
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "desktop.h"

#include <cstddef>
#include <cstdint>

namespace desktop::iwlmld {
// Intel's connectivity vendor GUID for Wi-Fi's variables, and the two read here.
inline constexpr const char *kWlanVariables = "92daaf2f-c02b-455b-b2ec-f5a3594f4aea";
inline constexpr const char *kSarVariable = "UefiCnvWlanWRDS";
inline constexpr const char *kGeoVariable = "UefiCnvWlanWGDS";

// Decode a variable's value into `sar`, as Linux's iwl_uefi_get_wrds_table and
// iwl_uefi_get_wgds_table do: null if it was used, otherwise why not. A disabled WRDS table is not
// an error, but leaves `sar->limited` zero.
const char *readSarTable(const uint8_t *value, size_t size, iwlmld_sar &sar);
const char *readGeoTable(const uint8_t *value, size_t size, iwlmld_sar &sar);
} // namespace desktop::iwlmld

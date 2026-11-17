/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The display core types dcn_calcs.h names in its declarations
 *   Desktop Drivers
 **********************************************************/
// dcn_calcs.h declares the kernel's glue around the calculation, which drivers/amdgpu/bandwidth.cpp
// replaces; these let those declarations parse.
#pragma once
#include "dm_services.h"

struct dc;
struct dc_state;
struct dm_pp_clock_levels_with_voltage;

enum dc_validate_mode {
  DC_VALIDATE_MODE_ONLY,
  DC_VALIDATE_MODE_AND_PROGRAMMING,
};

// The GFX9 swizzle modes, as dc_hw_types.h numbers them.
enum swizzle_mode_values {
  DC_SW_LINEAR = 0,
  DC_SW_256B_S = 1,
  DC_SW_256_D = 2,
  DC_SW_256_R = 3,
  DC_SW_4KB_S = 5,
  DC_SW_4KB_D = 6,
  DC_SW_4KB_R = 7,
  DC_SW_64KB_S = 9,
  DC_SW_64KB_D = 10,
  DC_SW_64KB_R = 11,
  DC_SW_VAR_S = 13,
  DC_SW_VAR_D = 14,
  DC_SW_VAR_R = 15,
  DC_SW_64KB_S_T = 17,
  DC_SW_64KB_D_T = 18,
  DC_SW_4KB_S_X = 21,
  DC_SW_4KB_D_X = 22,
  DC_SW_4KB_R_X = 23,
  DC_SW_64KB_S_X = 25,
  DC_SW_64KB_D_X = 26,
  DC_SW_64KB_R_X = 27,
  DC_SW_VAR_S_X = 29,
  DC_SW_VAR_D_X = 30,
  DC_SW_VAR_R_X = 31,
  DC_SW_MAX = 32,
  DC_SW_UNKNOWN = DC_SW_MAX
};

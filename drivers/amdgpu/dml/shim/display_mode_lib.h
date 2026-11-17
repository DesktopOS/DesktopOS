/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The part of the display mode library the DCN 1.0 deadlines use
 *   Desktop Drivers
 **********************************************************/
// The kernel's display_mode_lib.h carries every later display engine's mode support as well. The
// DCN 1.0 request and deadline calculation (dml1_display_rq_dlg_calc.c) reads only the IP and
// bounding box parameters.
#pragma once
#include "dm_services.h"

#include "display_mode_enums.h"
#include "display_mode_structs.h"

struct display_mode_lib {
  struct _vcs_dpi_ip_params_st ip;
  struct _vcs_dpi_soc_bounding_box_st soc;
};

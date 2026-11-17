/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Linux's display core services give the bandwidth calculation
 *   Desktop Drivers
 **********************************************************/
// The vendored DCN 1.0 calculation in drivers/amdgpu/dml includes this as the kernel's
// dm_services.h. It needs only its types, string functions and assertions. See
// drivers/amdgpu/README.md, Working out a schedule.
#pragma once
#include "os_types.h"

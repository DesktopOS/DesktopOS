/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the Machines service and its monitors share
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include <stdint.h>

namespace desktop::machines {

// The monitor, which the service starts for each guest, restricted to the channel it is given.
inline constexpr char kMonitorProgram[] = "/Desktop/Tools/Monitor";

// The startup handle IDs of the channels it is given: it calls MachineHost on the first, and
// serves MachineGuest on the second.
inline constexpr uint32_t kHostStartupHandle = 1;
inline constexpr uint32_t kGuestStartupHandle = 2;

// Where the Linux component is installed, and its files.
inline constexpr char kLinuxKernel[] = "/User/Apps/Linux/Kernel";
inline constexpr char kLinuxImage[] = "/User/Apps/Linux/System.img";
} // namespace desktop::machines

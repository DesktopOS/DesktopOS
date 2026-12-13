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

// The monitor, which the service starts for each guest, restricted to the channels it is given and
// to kLinuxState.
inline constexpr char kMonitorProgram[] = "/Desktop/Tools/Monitor";

// The startup handle IDs of the channels it is given: it calls MachineHost on the first, and
// serves MachineGuest on the second.
inline constexpr uint32_t kHostStartupHandle = 1;
inline constexpr uint32_t kGuestStartupHandle = 2;

// Where the Linux component is installed, and its files.
inline constexpr char kLinuxKernel[] = "/User/Apps/Linux/Kernel";
inline constexpr char kLinuxImage[] = "/User/Apps/Linux/System.img";

// What Linux keeps, which the monitor may write: its disk, a sparse file kDiskSize long, made when
// first started. See services/machines.md#the-disk.
inline constexpr char kLinuxState[] = "/User/State/Linux";
inline constexpr char kLinuxDisk[] = "/User/State/Linux/Disk.img";
inline constexpr uint64_t kDiskSize = uint64_t{1} << 40;

// Linux saved as it first starts, which every later start resumes, and a guest saved once it ran
// nothing for a while, which the next start resumes once. See services/machines.md#saved-guests.
inline constexpr char kImageState[] = "/User/State/Linux/Image.state";
inline constexpr char kGuestState[] = "/User/State/Linux/Guest.state";

// The ports the saved guest's servers listened on, one to a line, which the service listens on
// while it is saved, after a restart too.
inline constexpr char kGuestPorts[] = "/User/State/Linux/Guest.ports";
} // namespace desktop::machines

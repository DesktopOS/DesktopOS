/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What VmManager and its workers share
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <stdint.h>

namespace desktop::vms {

// The worker, which the service starts for each guest, restricted to the channels it is given and
// to kLinuxState.
inline constexpr char kWorkerProgram[] = "/Desktop/Tools/VmWorker";

// The startup handle IDs of the channels it is given: it calls VmHost on the first, and
// serves VmGuest on the second.
inline constexpr uint32_t kHostStartupHandle = 1;
inline constexpr uint32_t kGuestStartupHandle = 2;

// Where the Linux component is installed, and its files.
inline constexpr char kLinuxKernel[] = "/User/Apps/Linux/Kernel";
inline constexpr char kLinuxImage[] = "/User/Apps/Linux/System.img";

// The time zones, which the worker reads Linux's from (services/time.md#the-database).
inline constexpr char kZoneDirectory[] = "/Desktop/Data/Zoneinfo";

// What Linux keeps, which the worker may write: its disk, a sparse file kDiskSize long, made when
// first started. See services/vms.md#the-disk.
inline constexpr char kLinuxState[] = "/User/State/Linux";
inline constexpr char kLinuxDisk[] = "/User/State/Linux/Disk.img";
inline constexpr uint64_t kDiskSize = uint64_t{1} << 40;

// Linux saved as it first starts, which every later start resumes, and a guest saved once it ran
// nothing for a while, which the next start resumes once. See services/vms.md#saved-guests.
inline constexpr char kImageState[] = "/User/State/Linux/Image.state";
inline constexpr char kGuestState[] = "/User/State/Linux/Guest.state";

// The ports the saved guest's servers listened on, one to a line, which the service listens on
// while it is saved, after a restart too.
inline constexpr char kGuestPorts[] = "/User/State/Linux/Guest.ports";
} // namespace desktop::vms

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What VmManager and its workers share
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <applications/identity.h>
#include <stdint.h>

namespace desktop::vms {

// The worker, which the service starts for each guest, restricted to the channels it is given and
// to the guest's own state.
inline constexpr char kWorkerProgram[] = "/Desktop/Tools/VmWorker";

// The startup handle IDs of the channels it is given: it calls VmHost on the first, and
// serves VmGuest on the second.
inline constexpr uint32_t kHostStartupHandle = 1;
inline constexpr uint32_t kGuestStartupHandle = 2;

// Where the Linux component is installed, and its files.
using applications::kLinuxKernel;
inline constexpr char kLinuxImage[] = "/User/Apps/Linux/System.img";

// The time zones, which the worker reads Linux's from (services/time.md#the-database).
inline constexpr char kZoneDirectory[] = "/Desktop/Data/Zoneinfo";

// What the guest every command shares keeps, which its worker may write. An isolated guest has a
// folder like it (guests.h). See services/vms.md#the-disk.
inline constexpr char kLinuxState[] = "/User/State/Linux";

// In a guest's folder: its disk, a sparse file kDiskSize long, made when first started; the guest
// saved once it ran nothing for a while, which the next start resumes once; and the ports the saved
// guest's servers listened on, one to a line, which the service listens on while the shared guest
// is saved, after a restart too.
inline constexpr char kDiskName[] = "/Disk.img";
inline constexpr char kGuestStateName[] = "/Guest.state";
inline constexpr char kGuestPortsName[] = "/Guest.ports";
inline constexpr uint64_t kDiskSize = uint64_t{1} << 40;

// Linux saved as it first starts, which every later start of any guest resumes. Each worker may
// read it, and one that saves it does so in its guest's folder, from where the service moves it
// here. See services/vms.md#saved-guests.
inline constexpr char kImageFolder[] = "/User/State/VmManager/Image";
inline constexpr char kImageStateName[] = "/Image.state";
} // namespace desktop::vms

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Preparing a disk for an install
 *   Desktop Setup Library
 **********************************************************/
#pragma once
#include "disks.h"
#include "format.h"
#include "partition.h"

#include <base/async.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Gives a disk the partitions an install needs that it does not have: an EFI system partition, two
// system slots, so that one build can be kept while the next is written, and a user volume. They go
// into its free space, and what is there already is left alone. See
// services/storage.md#preparing-a-disk.
namespace desktop::setup {

// What each is made. An EFI system partition holds up to three sets of boot files while an install
// writes one, and a slot a system volume with room for later ones to be larger.
inline constexpr uint64_t kEfiBytes = 512ull * 1024 * 1024;
inline constexpr uint64_t kSlotBytes = 1024ull * 1024 * 1024;
inline constexpr size_t kSlots = 2;

// The least a user volume is made.
inline constexpr uint64_t kUserBytes = 1024ull * 1024 * 1024;

// What a disk would be given, and where.
struct Preparation {
  std::vector<Space> efi;
  std::vector<Space> slots;
  std::vector<Space> user;

  bool empty() const { return efi.empty() && slots.empty() && user.empty(); }
};

// Works out what `disk` needs, with a user volume in the largest space left if `user`. `erased`
// does so for the disk with an empty partition table, whatever it has now. One slot will do where
// there is no room for two.
bool plan(const Survey &survey, const Disk &disk, bool erased, bool user, Preparation &into,
          Report &report);

// Whether a disk has a user volume: one that is marked, or /User's.
bool hasUserVolume(const Survey &survey, const Disk &disk);

// Makes the partitions planned for `disk` in one change to its table, and formats them: the EFI
// system partition as FAT32 and the user volume as `volume`, which is marked as one. The slots are
// left empty. `into` receives the user volume's.
base::Async<bool> prepare(Services &services, const Survey &survey, const Disk &disk,
                          const Preparation &preparation, const NewVolume &volume, Formatted &into);
} // namespace desktop::setup

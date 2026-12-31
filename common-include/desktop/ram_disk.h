/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Disks a boot loader places in memory
 *   Desktop Shared Component
 **********************************************************/
#pragma once
#include <stdint.h>

// How the EFI loader finds disk images in files, and how an ARM machine's kernel finds them in
// memory. Compiled by both, so it may only use fixed-width integers. See kernel/boot.md#ram-disks.
namespace desktop {

// The most disks a loader places. Two are expected, the system and data volumes.
inline constexpr unsigned kMaxRamDisks = 4;

// The block size drivers/ramdisk serves, which every disk is a multiple of.
inline constexpr uint64_t kRamDiskBlockSize = 512;

// A RAM disk file may be an image with its trailing zeros removed, followed by this trailer naming
// the image's full size. The loader restores the zeros, so a volume that is mostly empty space is
// not carried across the network. Written by tools/mkramdisk.py.
inline constexpr char kRamDiskTrailerMagic[8] = {'D', 'T', 'O', 'P', 'R', 'A', 'M', 'D'};

struct RamDiskTrailer {
  char magic[8];
  uint64_t diskSize;
};

// The page after a boot archive that has RAM disks behind it, in the one ramdisk an ARM machine's
// kernel is given (tools/mkinitrd.py). The disks follow it in order, each a whole number of blocks
// and starting on a page.
inline constexpr char kRamDiskListMagic[8] = {'D', 'T', 'O', 'P', 'D', 'I', 'S', 'K'};

struct RamDiskList {
  char magic[8];

  // In bytes, up to the first that is zero.
  uint64_t sizes[kMaxRamDisks];
};
} // namespace desktop

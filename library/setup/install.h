/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Installing a build
 *   Desktop Setup Library
 **********************************************************/
#pragma once
#include "bootfiles.h"
#include "build.h"
#include "disks.h"
#include "partition.h"

#include <base/async.h>
#include <cstdint>
#include <string>
#include <vector>

// Copies a build onto a disk it can boot from: the system volume into a system slot, and the
// loader, kernel, boot archive and command line into kInstallDirectory on the same disk's EFI
// system partition, or another that is asked for. See kernel/boot.md#installing-to-a-disk.
//
// A system slot is a GPT partition named kSlotName. With two, the slot written is the one
// the build kept to fall back to does not occupy, and the EFI system partition is changed last,
// once the file system has verified the written slot's seal, so a failed install leaves the
// installed build bootable. The new build counts its boots until it is confirmed to have reached
// the desktop, and the loader starts the kept one instead if it never does.
namespace desktop::setup {

// What an install is told to use in place of its own choice: the disk whose slots to choose from, a
// slot by its unique GUID, and an EFI system partition, on any disk, as find() names one. Empty for
// its own choice.
struct Choice {
  std::string disk;
  std::string slot;
  std::string esp;
};

// Where an install goes, which is decided before anything is written. The pointers are into the
// survey it was chosen from.
struct Target {
  const Partition *slot = nullptr;
  const Partition *esp = nullptr;

  // What is on the EFI system partition now.
  Installed installed;

  // Whether the slot chosen holds the only copy of the installed build's system volume, so the disk
  // boots nothing until the install finishes.
  bool lastCopy = false;
};

// Chooses a slot and an EFI system partition. `systemBytes` is the size of the system volume that
// needs a slot, as far as it is known, for what is said when there is none.
bool chooseTarget(const Survey &survey, const Choice &choice, uint64_t systemBytes, Target &into,
                  Report &report);

// Finds the EFI system partition holding an installed build: the one asked for, as find() names
// one, or else the one this boot's loader came from, or the only one that does, on any disk.
bool findInstalled(const Survey &survey, const std::string &asked, const Partition *&esp,
                   Report &report);

// Whether writing the chosen slot would destroy nothing but a system volume, and there is room for
// what is known of `build`'s size, in the slot and on the EFI system partition. With `overwrite`, a
// slot holding another kind of volume will do, though never the running system's or /User's, and so
// will another system's loader where the boot files go.
bool checkTarget(const Survey &survey, const Target &target, const Build &build, bool overwrite,
                 Report &report);

// Something in the way of an install, as it would be reported.
struct Obstacle {
  Problem kind = Problem::kFailed;
  std::string text;
};

// Everything found in the way of installing `build`, which has been identified, on `disk`, so that
// a person can be told all of it before anything is tried. `into` is where it would go, if nothing
// is.
std::vector<Obstacle> obstacles(const Survey &survey, const Disk &disk, const Build &build,
                                Target &into);

// Whether the disk already boots `build`, which has been identified: the EFI system partition holds
// its boot files, and a slot the system volume their archive names.
bool alreadyInstalled(const Survey &survey, const Target &target, const Build &build);

// The command line an install writes when none is given. A fetched build is an update, so it keeps
// the installed one; the running build carries the running one, so a network boot naming a
// persistent user volume installs a system using the same one.
std::string defaultCommandLine(const Target &target, const Build &build);

// The source an install records beside `build`: its own if it was fetched, and the installed
// build's otherwise.
std::string recordedSource(const Target &target, const Build &build);

// Writes `build`, which has been loaded, to `target`, and flushes every volume. `removable` also
// installs it at the firmware's fallback path, for a disk nothing else boots from.
base::Async<bool> install(Services &services, const Target &target, Build &build,
                          const std::string &commandLine, bool removable);

// Marks a volume as a user volume, which the next boot may link /User to without user=, or takes
// the mark away. `mount` is one the survey found. See services/storage.md#marking-a-user-volume.
base::Async<bool> markUserVolume(Services &services, const Mount &mount, bool marking);
} // namespace desktop::setup

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the firmware starts
 *   Desktop Setup Library
 **********************************************************/
#pragma once
#include "disks.h"

#include <base/async.h>
#include <cstdint>
#include <string>
#include <vector>

// The UEFI firmware's boot entries, through the partition layer, which a program needs
// volumes:boot to ask. See services/storage.md#boot-entries.
namespace desktop::setup {

// What the entry an install adds is called in the firmware's menu.
inline constexpr const char *kEntryName = "DesktopOS";

struct BootEntry {
  // Its variable is `Boot####`, with this number in hexadecimal.
  uint16_t number = 0;
  std::string description;

  // Whether the firmware starts it in its turn, rather than passing over it.
  bool active = false;

  // The EFI program it starts, with backslashes, and the unique GUID of the partition holding it.
  // Empty for an entry that starts anything else.
  std::string partition;
  std::string path;
};

// kInstallDirectory as firmware writes it, with backslashes, and what an EFI system partition's
// installed build is started as: the loader there.
std::string installDirectory();
std::string installedLoader();

// The entries the firmware tries, in order. `supported` is false, and there are none, on a machine
// whose firmware keeps none that this system can reach.
base::Async<bool> bootEntries(Services &services, std::vector<BootEntry> &into, bool &supported);

// Has the firmware start the build installed on `esp` before anything else, unless an entry does
// already, which is left where it is in the order. `added` receives which.
base::Async<bool> addBootEntry(Services &services, const Partition &esp, bool &added);
} // namespace desktop::setup

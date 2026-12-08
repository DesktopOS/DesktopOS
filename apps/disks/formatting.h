/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Formatting a partition from a command line
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "../../library/setup/format.h"

#include <base/async.h>
#include <functional>
#include <string>

// What mkdesktopfs and mkfat share: each is its options over this. See
// services/storage.md#formatting-a-partition.
namespace desktop::disks {

struct Formatting {
  const char *program = nullptr;

  // The partition, by its name in the partition layer, its unique GUID or its volume's mount point.
  std::string partition;
  setup::NewVolume volume;
  bool force = false;
  bool dryRun = false;

  // Asks for the password to encrypt the volume under, once it is known that it will be made. Not
  // encrypted if null.
  std::function<bool(std::string &)> password;
};

// Says what is formatted and what that replaces, which needs `force`, then formats it and says
// where it is mounted.
base::Async<bool> format(setup::Services &services, const setup::Survey &survey,
                         Formatting &options);
} // namespace desktop::disks

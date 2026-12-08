/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Formatting a partition
 *   Desktop Setup Library
 **********************************************************/
#pragma once
#include "disks.h"

#include <base/async.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Makes an empty desktopfs volume in a partition, as tools/mkdesktopfs.py does from another system:
// the layout is desktopfs::EmptyVolume's, which matches that tool's byte for byte. The partition is
// claimed from the partition layer while it is written, which withdraws whatever the VFS had
// mounted from it, and the VFS mounts the new volume once the claim is closed. See
// services/storage.md#formatting-a-partition.
namespace desktop::setup {

// The longest label a desktopfs volume has, in bytes of UTF-8.
inline constexpr size_t kDesktopLabelSize = 64;

// A volume's identity, which user= names.
struct Uuid {
  uint8_t bytes[16] = {};
};

// Reads a UUID in its canonical form, as a volume's identity shows it, with or without
// `desktopfs:`.
bool parseUuid(std::string_view text, Uuid &into);

// Makes a random UUID, version 4 in RFC 9562's terms, as tools/mkdesktopfs.py --uuid random does.
bool randomUuid(Uuid &into);

// `desktopfs:` and the UUID, as a mount's identifier gives it.
std::string identity(const Uuid &uuid);

// What the front of a partition says it holds, such as "an NTFS volume", or empty if it holds
// nothing recognized or cannot be read.
base::Async<std::string> recognize(Services &services, const Partition &partition);

// What formatting the partition would destroy that is worth asking about: a mounted volume, another
// system's file system, which `recognized` is, or a partition firmware or another system relies on.
// Each reads after the partition's name, as "holds an NTFS volume" does. Empty if there is nothing.
std::vector<std::string> holdings(const Survey &survey, const Partition &partition,
                                  const std::string &recognized);

// What giving a disk a new partition table would destroy besides its partitions, which a file
// system in the whole of the disk is, read as above. Empty for a disk that is blank, or has a
// table that is read.
base::Async<std::string> holding(Services &services, const Survey &survey, const Disk &disk);

// The same as one clause.
std::string joined(const std::vector<std::string> &parts);

// A desktopfs volume to make.
struct NewVolume {
  std::string label;
  Uuid uuid;

  // Marked as a user volume, which /User may link to without user= naming it.
  bool user = false;

  // Encrypted under a new key, which this password and a recovery key both unlock, unless empty.
  std::string password;
};

// Whether `volume` is one that can be made in `partition`. The running system's is refused; what
// else the partition holds is holdings()'s to say.
bool canFormat(const Survey &survey, const Partition &partition, const NewVolume &volume,
               Report &report);

// What was made.
struct Formatted {
  // Where the new volume is mounted, or empty if it was not.
  std::string target;

  // The key that unlocks an encrypted volume whose password is lost, as it is written down. It is
  // not kept anywhere, so whoever formats the volume has to show it, and is given it as soon as the
  // volume is written, even when mounting or unlocking it then fails.
  std::string recovery;
};

// Replaces whatever `partition` holds with `volume`, and waits for the VFS to mount it. An
// encrypted one is unlocked, which needs vfs:unlock.
base::Async<bool> format(Services &services, const Partition &partition, const NewVolume &volume,
                         Formatted &into);
} // namespace desktop::setup

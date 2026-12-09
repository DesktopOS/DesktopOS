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

// Makes an empty desktopfs or FAT32 volume in a partition, and changes a volume's label. The
// layouts are the file systems' own: desktopfs::EmptyVolume, which matches tools/mkdesktopfs.py's
// byte for byte, and fat::EmptyVolume. The partition is claimed from the partition layer while it
// is written, which withdraws whatever the VFS had mounted from it, and the VFS mounts the new
// volume once the claim is closed. See services/storage.md#formatting-a-partition.
namespace desktop::setup {

// The kinds of volume there are to make. FAT32 is for what other systems and firmware have to read.
enum class Kind {
  kDesktop,
  kFat,
};

// The longest label each has: in bytes of UTF-8, and in characters, which are ASCII and which FAT
// keeps in upper case.
inline constexpr size_t kDesktopLabelSize = 64;
inline constexpr size_t kFatLabelSize = 11;

// Whether a volume of a kind can have a label. None, the empty string, always can be.
bool canLabel(Kind kind, const std::string &label, Report &report);

// A label it can have, as it keeps it.
std::string keptLabel(Kind kind, std::string label);

// Whether `name` is a user name, which a user volume is labeled with where the person using the
// system is asked for one; see services/storage.md#the-user-name.
bool canName(const std::string &name, Report &report);

// A volume's identity, which user= names.
struct Uuid {
  uint8_t bytes[16] = {};
};

// Reads a UUID in its canonical form, as a volume's identity shows it, with or without
// `desktopfs:`.
bool parseUuid(std::string_view text, Uuid &into);

// Makes a random UUID, version 4 in RFC 9562's terms, as tools/mkdesktopfs.py --uuid random does.
bool randomUuid(Uuid &into);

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

// Phrases as one, such as "a, b and c".
std::string joined(const std::vector<std::string> &parts);

// A volume to make.
struct NewVolume {
  Kind kind = Kind::kDesktop;
  std::string label;

  // A FAT volume's identity is the first four bytes.
  Uuid uuid;

  // The rest are a desktopfs volume's alone. Marked as a user volume, which may be
  // mounted at /User without user= naming it.
  bool user = false;

  // Encrypted under a new key, which this password and a recovery key both unlock, unless empty.
  std::string password;
};

// The volume's identity, as its mount's identifier will give it.
std::string identity(const NewVolume &volume);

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

// Gives the volume mounted from `partition` another label, or none. `into` receives it as the
// volume keeps it. The volume stays mounted where it is, and its mount point is named by the label
// the next time it is mounted.
base::Async<bool> relabel(Services &services, const Partition &partition, const std::string &label,
                          std::string &into);
} // namespace desktop::setup

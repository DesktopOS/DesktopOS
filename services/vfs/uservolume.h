/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Choosing the user volume
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <optional>
#include <stddef.h>
#include <string>
#include <vector>

namespace desktop::vfs {

// A volume the namespace found at boot, as choosing the user volume sees it. The system volume is
// not one.
struct UserCandidate {
  // Its format-qualified identity, which user= names.
  std::string identifier;

  // Whether its format says it was made to hold a person's files and would write it
  // (Format::userVolume): a volume formatted as a user volume, neither sealed nor a replica.
  bool marked = false;

  // Whether it came with the system: on the disk the system volume was read from or, when that is a
  // RAM disk, on another RAM disk, as a network boot's data volume is.
  bool booted = false;
};

// What choosing found.
struct UserChoice {
  enum class Outcome {
    // `index` is the user volume.
    kChosen,
    // No volume is: user=none, or no user= and no marked volume.
    kNone,
    // user= names a volume that is not there.
    kMissing,
    // Several could be, so the person chooses at the lock screen, starting at `index`.
    kAsk,
  };

  Outcome outcome = Outcome::kNone;
  size_t index = 0;
};

// Chooses the user volume from the volumes found at boot. `named` is what user= says: absent with
// no user=, empty for user=none, else an identity.
//
// With an identity, the one volume that has it, marked or not; several with it are copies of one
// person's files that have gone their own ways, which only the person can choose between. Without
// user=, the one marked volume, and the person chooses between several, starting at one that came
// with the system. This performs no I/O. See services/storage.md#the-system-and-user-volumes.
UserChoice chooseUserVolume(const std::optional<std::string> &named,
                            const std::vector<UserCandidate> &volumes);

// Whether a volume is one the person may choose at the lock screen: a marked one, or one user=
// names.
bool offersUserVolume(const std::optional<std::string> &named, const std::string &identifier,
                      bool marked);

// Whether a volume arriving after boot, `identifier`, becomes the user volume while there is none:
// the one user= names, or the one chosen at boot, `chosen`, come back. A marked volume no one chose
// stays an ordinary volume, so plugging one in cannot change a running system's /User. One chosen
// at the lock screen in place of the one user= names is the only one that does.
bool becomesUserVolume(const std::optional<std::string> &named, const std::string &chosen,
                       const std::string &identifier);
} // namespace desktop::vfs

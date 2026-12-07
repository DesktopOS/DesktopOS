/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Choosing the user volume
 *   Desktop Core Program
 **********************************************************/
#include "uservolume.h"

namespace desktop::vfs {

UserChoice chooseUserVolume(const std::optional<std::string> &named,
                            const std::vector<UserCandidate> &volumes) {
  UserChoice choice;
  if (named && named->empty()) {
    return choice;
  }

  size_t matches = 0;
  for (size_t index = 0; index < volumes.size(); ++index) {
    const auto &volume = volumes[index];
    if (named ? (volume.identifier != *named) : !volume.marked) {
      continue;
    }

    // The first, or the first that came with the system.
    if (!matches++ || (volume.booted && !volumes[choice.index].booted)) {
      choice.index = index;
    }
  }

  if (matches > 1) {
    choice.outcome = UserChoice::Outcome::kAsk;
  } else if (matches) {
    choice.outcome = UserChoice::Outcome::kChosen;
  } else if (named) {
    choice.outcome = UserChoice::Outcome::kMissing;
  }
  return choice;
}

bool offersUserVolume(const std::optional<std::string> &named, const std::string &identifier,
                      bool marked) {
  return marked || (named && !named->empty() && (identifier == *named));
}

bool becomesUserVolume(const std::optional<std::string> &named, const std::string &chosen,
                       const std::string &identifier) {
  if (!chosen.empty()) {
    return identifier == chosen;
  }
  return named && !named->empty() && (identifier == *named);
}
} // namespace desktop::vfs

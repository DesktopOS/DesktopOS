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

  if (named) {
    if (named->empty()) {
      return choice;
    }

    for (size_t index = 0; index < volumes.size(); ++index) {
      if (volumes[index].identifier == *named) {
        choice.matches.push_back(index);
      }
    }
  } else {
    // Those that came with the system, if any of them is marked, and otherwise every marked one.
    for (auto booted : {true, false}) {
      for (size_t index = 0; index < volumes.size(); ++index) {
        if (volumes[index].marked && (!booted || volumes[index].booted)) {
          choice.matches.push_back(index);
        }
      }
      if (!choice.matches.empty()) {
        break;
      }
    }
  }

  if (choice.matches.size() == 1) {
    choice.outcome = UserChoice::Outcome::kChosen;
    choice.index = choice.matches.front();
    choice.matches.clear();
  } else if (choice.matches.size() > 1) {
    choice.outcome = named ? UserChoice::Outcome::kDuplicated : UserChoice::Outcome::kAmbiguous;
  } else if (named) {
    choice.outcome = UserChoice::Outcome::kMissing;
  }

  return choice;
}

bool becomesUserVolume(const std::optional<std::string> &named, const std::string &chosen,
                       const std::string &identifier) {
  if (named) {
    return !named->empty() && (identifier == *named);
  }
  return !chosen.empty() && (identifier == chosen);
}
} // namespace desktop::vfs

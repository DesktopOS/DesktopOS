/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace desktop::audio {

// When the service holds the machine awake (Power.hold), and the reason it gives: while anything
// but silence has played in the last kQuiet, naming the applications whose streams sounded in that
// time. Pure policy, as the mixer is; times are microseconds on the monotonic clock, passed in. See
// services/audio.md#keeping-the-machine-awake.
class Keeping {
public:
  // How long silence lasts before the hold goes, so a pause between tracks keeps it.
  static constexpr uint64_t kQuiet = 5'000'000;

  // A period was mixed at `now`. `sounding` names the applications whose streams put anything but
  // silence into it; it is empty when the period played silence, as a muted one does. True if the
  // reason changed.
  bool period(std::span<const std::string> sounding, uint64_t now) {
    auto changed = false;
    for (const auto &application : sounding) {
      auto found = std::ranges::find(heard_, application, &Heard::application);
      if (found == heard_.end()) {
        heard_.push_back({application, now});
        changed = true;
      } else {
        found->last = now;
      }
    }
    return std::erase_if(heard_,
                         [now](const Heard &heard) { return now - heard.last >= kQuiet; }) != 0 ||
           changed;
  }

  // Playing stopped: no stream is configured, so nothing sounds until one is. True if the reason
  // changed.
  bool stopped() { return std::exchange(heard_, {}).size() != 0; }

  // The hold's reason, "playing sound from A", "from A and B" or "from A, B and C", the
  // applications in order of name; empty when nothing should be held.
  std::string reason() const {
    std::vector<std::string> names;
    for (const auto &heard : heard_) {
      names.push_back(heard.application.empty() ? "a system program" : heard.application);
    }
    if (names.empty()) {
      return {};
    }
    std::ranges::sort(names);
    names.erase(std::unique(names.begin(), names.end()), names.end());
    std::string text = "playing sound from ";
    for (size_t index = 0; index < names.size(); ++index) {
      if (index) {
        text += index + 1 == names.size() ? " and " : ", ";
      }
      text += names[index];
    }
    // Within the longest reason Power takes (services/power/holds.h).
    if (text.size() > kLongestReason) {
      text = "playing sound from " + std::to_string(names.size()) + " programs";
    }
    return text;
  }

  static constexpr size_t kLongestReason = 160;

private:
  struct Heard {
    std::string application;
    uint64_t last = 0;
  };
  std::vector<Heard> heard_;
};
} // namespace desktop::audio

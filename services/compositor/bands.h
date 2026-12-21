/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The band each program's windows give it
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace desktop::compositor {

// Which band each program's windows put it in, for processSetBand: focused for the program with
// the keyboard focus, visible for one showing a window, background for one whose windows are all
// hidden, and long hidden once none has shown for kLongHidden. See
// services/windows.md#program-bands.
//
// Pure policy, like Activations: programs are their Loader sessions, and times are microseconds on
// the monotonic clock, passed in.
class Bands {
public:
  // In the order and with the values of ProcessBand in base/system/process.h.
  enum class Band : uint8_t { kNone, kLongHidden, kBackground, kVisible, kFocused };

  // How long a program's windows go unseen before it counts as long hidden.
  static constexpr uint64_t kLongHidden = 5 * 60 * 1'000'000;

  // A program with windows: whether one of them has the keyboard focus, and whether one shows.
  struct Program {
    uint64_t session;
    bool focused;
    bool shown;
  };

  // The programs that have windows at `now`, each once. Returns the programs whose band changed,
  // with the new band: kNone for one that had windows and has none.
  std::vector<std::pair<uint64_t, Band>> update(std::span<const Program> programs, uint64_t now) {
    std::vector<std::pair<uint64_t, Band>> changed;
    for (auto &known : known_) {
      if (std::ranges::find(programs, known.session, &Program::session) == programs.end()) {
        changed.emplace_back(known.session, Band::kNone);
        known.band = Band::kNone;
      }
    }
    std::erase_if(known_, [](const Known &known) { return known.band == Band::kNone; });

    for (const auto &program : programs) {
      auto found = std::ranges::find(known_, program.session, &Known::session);
      if (found == known_.end()) {
        known_.push_back({program.session, Band::kNone, now});
        found = known_.end() - 1;
      }
      if (program.shown || program.focused) {
        found->hiddenSince = 0;
      } else if (!found->hiddenSince) {
        found->hiddenSince = now;
      }

      auto band = program.focused                             ? Band::kFocused
                  : program.shown                             ? Band::kVisible
                  : (now - found->hiddenSince >= kLongHidden) ? Band::kLongHidden
                                                              : Band::kBackground;
      if (band != found->band) {
        found->band = band;
        changed.emplace_back(program.session, band);
      }
    }
    return changed;
  }

  // When a program next falls to long hidden if nothing changes, or zero if none will.
  uint64_t nextDue() const {
    uint64_t due = 0;
    for (const auto &known : known_) {
      if (known.hiddenSince && (known.band == Band::kBackground)) {
        auto at = known.hiddenSince + kLongHidden;
        due = due ? std::min(due, at) : at;
      }
    }
    return due;
  }

private:
  struct Known {
    uint64_t session;
    Band band;

    // When its windows were last all hidden, or zero while one shows.
    uint64_t hiddenSince;
  };

  std::vector<Known> known_;
};
} // namespace desktop::compositor

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The microphone on the bar
 *   Desktop Microphone Service
 **********************************************************/
#pragma once
#include <bar/item.h>
#include <bar/programs.h>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

// The bar's microphone, which is there while a program records, naming it, while the microphones
// are muted, and for a while after either. Tested on the build machine. See
// services/microphones.md#on-the-bar.
namespace desktop::microphones {

struct Listed {
  std::string identity, name;
  bool operator==(const Listed &) const = default;
};

struct Shown {
  // The programs recording, and those that did last, which are named for a while after.
  std::vector<std::string> programs, last;
  // Whether a key muted or unmuted them a moment ago, which the bar says beside the icon.
  bool toggled = false;
  double level = 50;
  bool muted = false;
  std::vector<Listed> microphones;
  std::string chosen;
};

inline bar::State stateOf(const Shown &shown) {
  bar::State state;
  state.shown = !shown.programs.empty() || !shown.last.empty() || shown.muted || shown.toggled;
  auto percent = std::to_string(std::lround(shown.level)) + "%";
  state.name = "Microphone";
  state.icon.picture = shown.muted ? bar::Picture::MicrophoneMuted : bar::Picture::Microphone;
  state.notice = {shown.muted ? 0.0f : static_cast<float>(shown.level / 100),
                  shown.muted ? "Muted" : percent};
  if (!shown.programs.empty()) {
    state.tooltip = std::string(shown.muted ? "Muted microphone" : "Microphone") + " in use by " +
                    bar::programNames(shown.programs);
  } else if (!shown.last.empty()) {
    state.tooltip = "Microphone was used by " + bar::programNames(shown.last);
  } else {
    state.tooltip = shown.muted ? "Microphone (muted)" : "Microphone";
  }
  state.popup = bar::Popup::Level;
  state.level = {
      "Microphone level", shown.level, 0, 100, 1, 10, "%", {{"mute", "Mute", shown.muted, true}}};
  // A choice only where there is one to make.
  if (shown.microphones.size() > 1) {
    state.level.choicesName = "Input";
    for (const auto &microphone : shown.microphones) {
      state.level.choices.push_back({microphone.identity, microphone.name});
    }
    state.level.chosen = shown.chosen;
  }
  return state;
}
} // namespace desktop::microphones

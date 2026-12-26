/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Which output sound plays through
 *   Desktop Audio Service
 **********************************************************/
#pragma once
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace desktop::audio {

// Chooses among the outputs offered: a Bluetooth output or USB headphones from when they connect,
// until a person chooses another or they go; then the output a person chose, while it is offered;
// then the first built in, or else the first. Pure policy, as the mixer is. See
// services/audio.md#choosing-the-output.
class Choice {
public:
  enum class Kind { kBuiltIn, kDisplay, kBluetooth, kUsb, kUsbHeadphones };
  // Whether an output plays from when it connects until it goes.
  static bool takesOver(Kind kind) {
    return (kind == Kind::kBluetooth) || (kind == Kind::kUsbHeadphones);
  }
  struct Output {
    std::string identity;
    Kind kind = Kind::kBuiltIn;
  };

  // The choice the settings hold, or none if empty. True if it changed, which is as good as
  // choosing it.
  bool prefer(std::string identity) {
    if (identity == preferred_) {
      return false;
    }
    preferred_ = std::move(identity);
    connected_.clear();
    return true;
  }
  const std::string &preferred() const { return preferred_; }

  // An output that takes over was offered that was not before.
  void appeared(std::string identity) { connected_ = std::move(identity); }

  // A person chose `output`. One that takes over plays only until it goes, and leaves the choice it
  // interrupts as it was; true for any other, which is to be saved.
  bool choose(const Output &output) {
    if (takesOver(output.kind)) {
      connected_ = output.identity;
      return false;
    }
    connected_.clear();
    preferred_ = output.identity;
    return true;
  }

  // The index of the output to play through, or nothing when none is offered.
  std::optional<size_t> among(std::span<const Output> outputs) const {
    for (const auto *identity : {&connected_, &preferred_}) {
      for (size_t index = 0; index < outputs.size(); ++index) {
        if (!identity->empty() && (outputs[index].identity == *identity)) {
          return index;
        }
      }
    }
    for (size_t index = 0; index < outputs.size(); ++index) {
      if (outputs[index].kind == Kind::kBuiltIn) {
        return index;
      }
    }
    return outputs.empty() ? std::nullopt : std::optional<size_t>(0);
  }

private:
  std::string preferred_;
  std::string connected_;
};
} // namespace desktop::audio

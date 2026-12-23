/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Which volume the master volume is
 *   Desktop Audio Service
 **********************************************************/
#pragma once
#include <optional>

namespace desktop::audio {

// The volume the outputs share, which is saved, and the one the output playing keeps itself, as
// Bluetooth headphones do, which stands in for it while they are the output. So neither sets how
// loud the other plays. Percentages. Pure policy, as Choice is. See
// services/audio.md#master-volume.
class Levels {
public:
  double volume() const { return own_.value_or(shared_); }

  // The output wanted keeps `own` itself, or shares the others' with nothing.
  void use(std::optional<double> own) { own_ = own; }

  // The settings say what the shared volume is.
  void share(double percent) { shared_ = percent; }

  // A person set the volume. True if that is the shared one, which is to be saved.
  bool set(double percent) {
    if (own_) {
      own_ = percent;
      return false;
    }
    shared_ = percent;
    return true;
  }

private:
  double shared_ = 100;
  std::optional<double> own_;
};
} // namespace desktop::audio

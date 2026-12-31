/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Workspaces following fingers
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace desktop::compositor {

// Where a three-finger swipe has moved the workspaces to, and which one they settle on.
//
// Positions are in widths of the workspace: 0 shows the current one, 1 the one after it and -1 the
// one before. Travel is in millimeters of the fingers toward the next workspace, from where the
// swipe began, and speed in millimeters a second. Pure arithmetic, like the Gestures the travel
// comes from; the Screen moves the picture. See services/windows.md, Workspace transitions.
class WorkspaceSwipe {
public:
  // How far the fingers go to cross a whole workspace.
  static constexpr double kSpan = 50;

  // Lifted while moving at least this fast, and having gone at least this far, they go to the
  // workspace they were moving toward however little of it shows.
  static constexpr double kFlickSpeed = 40;
  static constexpr double kFlickTravel = 4;

  // The most of a workspace's width it can be pulled away from an edge with none beyond it.
  static constexpr double kGive = 0.1;

  // What the settling takes, in microseconds, at the least and the most.
  static constexpr uint64_t kShortest = 120'000;
  static constexpr uint64_t kLongest = 250'000;

  // Begins at `position`, where an earlier slide still under way has the workspaces. `before` and
  // `after` say whether there is a workspace on that side.
  WorkspaceSwipe(double position, bool before, bool after)
      : began_(position), before_(before), after_(after) {}

  // Where the workspaces are once the fingers have gone `travel`. Past the last workspace, and past
  // the one beside, they follow less and less.
  double moved(double travel) const {
    auto position = began_ + travel / kSpan;
    auto most = position > 0 ? (after_ ? 1.0 : 0.0) : (before_ ? 1.0 : 0.0);
    auto over = std::abs(position) - most;
    if (over <= 0) {
      return position;
    }
    // A pull at an edge gives, but there is nothing to show past the workspace beside this one.
    auto given = most > 0 ? 0 : kGive * over / (over + kGive);
    return std::copysign(most + given, position);
  }

  // What to do as the fingers lift: which workspace to go to, -1, 0 or 1, and how long the rest of
  // the way takes, so that it begins at about the fingers' speed.
  struct Settling {
    int step = 0;
    uint64_t duration = kLongest;
  };
  Settling lifted(double travel, double speed) const {
    auto position = moved(travel);
    Settling settling;
    if ((std::abs(speed) >= kFlickSpeed) && (std::abs(travel) >= kFlickTravel)) {
      // Turned back, the fingers return it to where it was.
      settling.step = (speed > 0) != (travel > 0) ? 0 : speed > 0 ? 1 : -1;
    } else if (std::abs(position) >= 0.5) {
      settling.step = position > 0 ? 1 : -1;
    }
    if ((settling.step > 0 && !after_) || (settling.step < 0 && !before_)) {
      settling.step = 0;
    }

    // The ease the rest is drawn with begins at three times its average speed.
    auto rest = settling.step - position;
    if (auto widths = speed / kSpan; (rest > 0) == (widths > 0) && widths != 0) {
      auto microseconds = std::min(3 * rest / widths * 1e6, static_cast<double>(kLongest));
      settling.duration = std::max(kShortest, static_cast<uint64_t>(microseconds));
    }
    return settling;
  }

private:
  double began_;
  bool before_;
  bool after_;
};
} // namespace desktop::compositor

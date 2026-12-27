/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HDR from a panel's backlight
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <display/color.h>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace desktop::compositor {

// HDR on a panel whose one backlight is not at its brightest: while an HDR window is on the screen
// the backlight rises and the display engine darkens the picture by the same factor, so that
// ordinary windows look as they did and HDR ones may be that much brighter than white. This
// decides how far it has risen, and whether the picture is composed with room above white for it;
// the Screen does both. See services/color.md, HDR on the built-in panel.
class PanelHeadroom {
public:
  // What the picture is composed in the range of while it has room above white: as much as a film
  // graded to the usual peak needs, which is also the most the backlight rises.
  static constexpr display::color::HdrRange kRange{};
  // The most it rises on battery.
  static constexpr double kMostOnBattery = 2;
  // Less room than this is not worth composing for.
  static constexpr double kLeast = 1.25;
  // How long it stays up once no HDR window is on the screen, in microseconds.
  static constexpr uint64_t kLinger = 3'000'000;
  // How long after one step of its rise or fall the next is, and how much brighter it may get in a
  // second.
  static constexpr uint64_t kStep = 8'333;
  static constexpr double kRate = 3;

  // The panel now: the light ordinary white has at the brightness a person set, as a share of the
  // panel's brightest, whether the machine runs on its battery, and whether the panel may do this
  // at all.
  struct Panel {
    double light = 1;
    bool onBattery = false;
    bool allowed = false;
  };

  // How many times brighter than ordinary white an HDR window may get on `panel`, in steps of an
  // eighth so that setting the brightness does not change it for windows at every step; or one.
  static double offered(const Panel &panel) {
    if (!panel.allowed || !(panel.light > 0)) {
      return 1;
    }
    auto most = panel.onBattery ? kMostOnBattery : kRange.headroom();
    auto room = std::min(most, std::floor(8 / panel.light) / 8);
    return room < kLeast ? 1 : room;
  }

  // Whether the picture should be composed in kRange, and how many times brighter than ordinary
  // white the panel gets now, which is one until it has been.
  bool extended() const { return extended_; }
  double now() const { return now_; }

  // Moves on to `time`, in microseconds. `wanted` says whether an HDR window is on the screen, and
  // `ready` whether a picture composed as extended() last said is. Returns when to call this again,
  // or nothing where only a change of what it is given would matter.
  std::optional<uint64_t> advance(uint64_t time, const Panel &panel, bool wanted, bool ready) {
    // A step late, or the first after a rest, is no larger than others are.
    auto elapsed = std::min(time - std::exchange(advancedAt_, time), 2 * kStep);
    if (wanted) {
      wantedAt_ = time;
    }
    auto lingers = !wanted && extended_ && (time < wantedAt_ + kLinger);
    auto target = (wanted || lingers) ? offered(panel) : 1;
    // White made brighter leaves less room at once, since the backlight has no more to give.
    now_ = std::clamp(now_, 1.0, std::max(1.0, panel.light > 0 ? 1 / panel.light : 1.0));

    if (target > 1) {
      extended_ = true;
    }
    if (!extended_ || !ready) {
      return std::nullopt;
    }
    if (now_ != target) {
      auto factor = std::pow(kRate, static_cast<double>(elapsed) / 1'000'000);
      now_ = now_ < target ? std::min(target, now_ * factor) : std::max(target, now_ / factor);
      return time + kStep;
    }
    if (target == 1) {
      // Back where it began, which the last step showed.
      extended_ = false;
      return std::nullopt;
    }
    return lingers ? std::optional(wantedAt_ + kLinger) : std::nullopt;
  }

private:
  bool extended_ = false;
  double now_ = 1;
  uint64_t wantedAt_ = 0;
  uint64_t advancedAt_ = 0;
};

// What the panel is sent for each value of a picture composed in PanelHeadroom::kRange, in the
// panel's own primaries, while its backlight gives `headroom` times ordinary white: a point for
// each value of ten bits, red's, then green's, then blue's, each a fraction of one in sixteen bits,
// as ColorCurve's table has them. What is brighter than the backlight gives is held at its
// brightest. `gains` are the night light's, and `curve`, if there is one, what encodes linear light
// for the panel, laid out the same way; without it the panel's curve is sRGB's.
inline std::vector<uint16_t> panelTable(double headroom, const std::array<double, 3> &gains,
                                        std::span<const uint16_t> curve = {}) {
  constexpr size_t kPoints = 1024;
  const auto range = PanelHeadroom::kRange.headroom();
  auto points = curve.size() / 3;
  std::vector<uint16_t> table;
  table.reserve(3 * kPoints);
  for (size_t channel = 0; channel < 3; ++channel) {
    for (size_t point = 0; point < kPoints; ++point) {
      auto value = static_cast<double>(point) / (kPoints - 1);
      auto light = std::min(1.0, display::color::headroomDecode(value, range) * range / headroom *
                                     gains[channel]);
      auto encoded = 0.0;
      if (points < 2) {
        encoded = display::color::srgbEncode(light);
      } else {
        auto at = light * static_cast<double>(points - 1);
        auto below = std::min(static_cast<size_t>(at), points - 2);
        auto part = at - static_cast<double>(below);
        const auto *values = curve.data() + channel * points;
        encoded = (values[below] * (1 - part) + values[below + 1] * part) / 65535;
      }
      table.push_back(static_cast<uint16_t>(std::lround(std::clamp(encoded, 0.0, 1.0) * 65535)));
    }
  }
  return table;
}
} // namespace desktop::compositor

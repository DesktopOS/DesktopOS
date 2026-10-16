/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Volume and brightness notifications
 *   Desktop Shell
 **********************************************************/
#pragma once
#include <algorithm>
#include <memory>
#include <string>
#include <ui/control.h>
#include <ui/controls.h>

// What a brightness or volume key shows: the level it left, as a meter beside the key's picture and
// the percentage, in a passive HUD surface at the right under the bar. Only the keys show it; a
// slider or Settings changing the level does not. See apps/shell/launcher.md.
namespace desktop::shell::notice {

// A track the width it is given, filled in proportion to a percentage: the rule color for the
// track and the text color for the fill, so it reads on the HUD's dark background.
class MeterControl : public ui::Control {
public:
  explicit MeterControl(float percent) : percent_(std::clamp(percent, 0.0f, 100.0f)) {}

  ui::Role role() const override { return ui::Role::Label; }
  bool enabled(const ui::Element &) const override { return false; }
  bool focusable() const override { return false; }

  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &) const override {
    auto b = node.bounds;
    ui::Rect track{b.x, b.y + (b.height - kThickness) / 2, b.width, kThickness};
    p.box(track, p.colors.latched);
    p.box({track.x, track.y, track.width * percent_ / 100, track.height}, p.colors.text);
  }

private:
  static constexpr float kThickness = 6;
  float percent_;
};

inline ui::Element meter(std::string key, float percent) {
  ui::Element element;
  element.key = std::move(key);
  element.label = std::to_string(static_cast<int>(percent + 0.5f)) + "%";
  element.control = std::make_shared<const MeterControl>(percent);
  return element;
}

} // namespace desktop::shell::notice

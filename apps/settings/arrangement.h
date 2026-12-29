/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The picture of the displays a person arranges
 *   Desktop Settings
 **********************************************************/
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <ui/control.h>
#include <ui/controls.h>
#include <ui/paint.h>
#include <utility>
#include <vector>

namespace desktop::settings {

// A mode a display offers, as Compositor.outputs lists it.
struct ShownMode {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t refreshMillihertz = 0;
  // Its color is sent with less detail than its brightness (DisplayMode in window.capnp).
  bool subsampled = false;
  // It offers HDR.
  bool hdr = false;
  bool operator==(const ShownMode &) const = default;
};

// A display as the Display page shows it, from Compositor.outputs: where it sits and how large it
// is in the logical units every output shares, its scale in 120ths, its mode, and the modes it
// offers, preferred first.
struct ShownDisplay {
  uint32_t identifier = 0;
  std::string connector;
  std::string identity;
  std::string name;
  bool builtIn = false;
  bool inUse = false;
  int32_t x = 0;
  int32_t y = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t scale = 120;
  uint32_t pixelWidth = 0;
  uint32_t pixelHeight = 0;
  uint32_t refreshMillihertz = 0;
  // The slowest refresh rate its mode offers with variable refresh, zero for none, and whether it
  // has it.
  uint32_t slowestRefreshMillihertz = 0;
  bool variableRefresh = false;
  std::vector<ShownMode> modes;
  // What it is taken to show, as Compositor.outputs says (DisplayColor), and the color chosen for
  // it in system.display.displays, empty for none.
  std::string colorShown;
  uint16_t srgbCoverage = 0;
  uint16_t displayP3Coverage = 0;
  std::string colorChosen;
  // Its HDR, as Compositor.outputs reports it (OutputHdr): whether its mode offers it and whether
  // it is on, and the light of ordinary white in it and the brightest it shows, in cd/m², zero for
  // a panel that shows HDR by raising its backlight.
  bool hdrOffered = false;
  bool hdrOn = false;
  float hdrWhite = 0;
  float hdrPeak = 0;
  // The picture's size its EDID gives, zero where it gives none, and the scales offered it at its
  // mode, in 120ths, as Compositor.outputs reports them.
  uint32_t widthMillimeters = 0;
  uint32_t heightMillimeters = 0;
  std::vector<uint32_t> scales;

  // Whether it is sent HDR, as a monitor is and such a panel is not.
  bool litInHdr() const { return hdrOn && (hdrWhite > 0); }

  // What the page calls it: its EDID's name, "Built-in display" for one without, and otherwise
  // its connector's name.
  std::string title() const {
    if (!name.empty()) {
      return name;
    }
    return builtIn ? "Built-in display" : connector;
  }
};

// How the displays in use are drawn in a control's bounds: scaled by `factor` to fit inside its
// margin, their extent centered, so that (x, y) in logical units is at (originX + x * factor,
// originY + y * factor).
struct ArrangementFit {
  float factor = 0;
  float originX = 0;
  float originY = 0;

  static constexpr float kMargin = 24;

  static ArrangementFit of(const std::vector<ShownDisplay> &displays, ui::Rect bounds) {
    float right = 0, bottom = 0;
    for (const auto &display : displays) {
      right = std::max(right, static_cast<float>(display.x) + static_cast<float>(display.width));
      bottom = std::max(bottom, static_cast<float>(display.y) + static_cast<float>(display.height));
    }
    ArrangementFit fit;
    if (right <= 0 || bottom <= 0) {
      return fit;
    }
    auto roomWidth = std::max(0.0f, bounds.width - 2 * kMargin);
    auto roomHeight = std::max(0.0f, bounds.height - 2 * kMargin);
    fit.factor = std::min(roomWidth / right, roomHeight / bottom);
    fit.originX = bounds.x + (bounds.width - right * fit.factor) / 2;
    fit.originY = bounds.y + (bounds.height - bottom * fit.factor) / 2;
    return fit;
  }

  ui::Rect rect(const ShownDisplay &display) const {
    return {originX + static_cast<float>(display.x) * factor,
            originY + static_cast<float>(display.y) * factor,
            static_cast<float>(display.width) * factor,
            static_cast<float>(display.height) * factor};
  }
};

// Which display a press is dragging, from where, and where the pointer is now.
struct ArrangementState : ui::ControlState {
  std::optional<size_t> dragging;
  float pressX = 0, pressY = 0, x = 0, y = 0;
};

// The displays in use, each a rectangle where it sits beside the others, with its number and name.
// Dragging one moves it, and letting it go asks `placed` to put it where it was let go, in logical
// units, as Compositor.placeOutput takes it; the compositor decides where it really goes, which the
// next declaration shows. A press that does not move does nothing. Only the pointer moves them.
class ArrangementControl : public ui::Control {
public:
  static constexpr float kHeight = 180;

  ArrangementControl(std::vector<ShownDisplay> displays,
                     std::function<void(uint32_t identifier, int32_t x, int32_t y)> placed)
      : displays_(std::move(displays)), placed_(std::move(placed)) {}

  ui::Role role() const override { return ui::Role::Label; }
  // Taken by the pointer without an action of its own.
  bool enabled(const ui::Element &element) const override { return element.enabled; }
  bool focusable() const override { return false; }
  std::unique_ptr<ui::ControlState> created(const ui::Node &) const override {
    return std::make_unique<ArrangementState>();
  }
  ui::Size measure(const ui::Tree &, const ui::Node &, ui::Constraints constraints) const override {
    auto width = std::isfinite(constraints.maxWidth) ? constraints.maxWidth : 400.0f;
    return {width, kHeight};
  }

  ui::Grip press(ui::Tree &, ui::Node &node, const ui::PointerPress &press) const override {
    auto *state = ui::stateOf<ArrangementState>(node);
    auto fit = ArrangementFit::of(displays_, node.bounds);
    for (size_t index = 0; state && index < displays_.size(); ++index) {
      if (fit.rect(displays_[index]).contains(press.x, press.y)) {
        state->dragging = index;
        state->pressX = state->x = press.x;
        state->pressY = state->y = press.y;
        return ui::Grip::Capture;
      }
    }
    return ui::Grip::Taken;
  }
  bool drag(ui::Tree &, ui::Node &node, float x, float y) const override {
    auto *state = ui::stateOf<ArrangementState>(node);
    if (!state || !state->dragging) {
      return false;
    }
    state->x = x;
    state->y = y;
    return true;
  }
  bool release(ui::Tree &, ui::Node &node, float x, float y) const override {
    auto *state = ui::stateOf<ArrangementState>(node);
    if (!state || !state->dragging) {
      return false;
    }
    auto index = *state->dragging;
    state->dragging.reset();
    auto dx = x - state->pressX;
    auto dy = y - state->pressY;
    auto fit = ArrangementFit::of(displays_, node.bounds);
    if ((std::abs(dx) < ui::Tree::kDragThreshold && std::abs(dy) < ui::Tree::kDragThreshold) ||
        fit.factor <= 0 || !placed_) {
      return true;
    }
    const auto &display = displays_[index];
    auto placed = placed_;
    placed(display.identifier, display.x + static_cast<int32_t>(std::lround(dx / fit.factor)),
           display.y + static_cast<int32_t>(std::lround(dy / fit.factor)));
    return true;
  }

  void paint(ui::Painter &p, const ui::Tree &tree, const ui::Node &node,
             const ui::Shown &) const override {
    auto b = node.bounds;
    p.box(b, p.colors.desktop);
    p.sink(b);
    // A display's title is a line of text, as tall as the text makes one.
    const float line = 18 + tree.textGrowth();
    const auto *state = ui::stateOf<ArrangementState>(node);
    auto fit = ArrangementFit::of(displays_, b);
    auto drawOne = [&](size_t index, bool dragged) {
      auto r = fit.rect(displays_[index]);
      if (dragged) {
        r.x += state->x - state->pressX;
        r.y += state->y - state->pressY;
      }
      p.box(r, dragged ? p.colors.selection : p.colors.face);
      p.raise(r);
      auto ink = dragged ? p.colors.selectionText : p.colors.text;
      auto number = std::to_string(index + 1);
      auto title = number + "  " + displays_[index].title();
      if (p.width(title) > r.width - 8) {
        title = number;
      }
      if (p.width(title) <= r.width - 4 && r.height >= line) {
        p.text(title, r.x + (r.width - p.width(title)) / 2, r.y + (r.height - line) / 2, line, ink);
      }
    };
    auto dragging = state ? state->dragging : std::nullopt;
    for (size_t index = 0; index < displays_.size(); ++index) {
      if (index != dragging) {
        drawOne(index, false);
      }
    }
    // Over the others, where the pointer has it.
    if (dragging && *dragging < displays_.size()) {
      drawOne(*dragging, true);
    }
  }

  const std::vector<ShownDisplay> &displays() const { return displays_; }

private:
  std::vector<ShownDisplay> displays_;
  std::function<void(uint32_t, int32_t, int32_t)> placed_;
};

// The arrangement as an element: `displays` are the ones in use, in the order the page numbers
// them.
inline ui::Element arrangement(std::string key, std::vector<ShownDisplay> displays,
                               std::function<void(uint32_t, int32_t, int32_t)> placed) {
  ui::Element element;
  element.key = std::move(key);
  element.label = "Display arrangement";
  element.control =
      std::make_shared<const ArrangementControl>(std::move(displays), std::move(placed));
  return element;
}
} // namespace desktop::settings

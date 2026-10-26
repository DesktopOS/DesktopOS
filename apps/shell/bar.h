/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The bar's own controls
 *   Desktop Shell
 **********************************************************/
#pragma once
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <ui/control.h>
#include <ui/controls.h>
#include <ui/paint.h>
#include <utility>
#include <vector>

// What the bar draws that the UI library has no control for: a button for each workspace, a
// button for an application with its own icon, and the rule between groups. Each is flat, as the
// bar's icons are in the HUD palette: nothing at rest, `latched` under the pointer and the
// selection while held. A secondary press opens the menu the declaration gave it. See
// apps/shell/README.md.
namespace desktop::shell::controls {

// Text cut at a code point boundary, with an ellipsis, to fit `width`.
inline std::string fitted(const ui::Painter &p, std::string text, float width) {
  if (p.width(text) <= width) {
    return text;
  }
  static constexpr std::string_view kEllipsis = "…";
  while (!text.empty()) {
    do {
      text.pop_back();
    } while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80);
    if (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0xC0) {
      text.pop_back();
    }
    if (p.width(std::string(text) + std::string(kEllipsis)) <= width) {
      return text + std::string(kEllipsis);
    }
  }
  return {};
}

// What the bar's buttons share: the flat look, Enter while focused, and a context menu of the
// items they were declared with.
class ButtonControl : public ui::ContextMenuControl {
public:
  explicit ButtonControl(std::vector<ui::Element> menu) : menu_(std::move(menu)) {}

  ui::Role role() const override { return ui::Role::Button; }
  bool enters(const ui::Element &, bool focused) const override { return focused; }
  std::unique_ptr<ui::ControlState> created(const ui::Node &) const override {
    return std::make_unique<ui::ContextMenuState>();
  }
  bool context(ui::Tree &tree, ui::Node &node, float x, float y) const override {
    if (menu_.empty()) {
      return false;
    }
    openMenu(tree, node, x, y, menu_);
    return true;
  }

protected:
  static void plate(ui::Painter &p, ui::Rect b, const ui::Shown &shown) {
    if (shown.held) {
      p.box(b, p.colors.selection);
    } else if (shown.pointed) {
      p.box(b, p.colors.latched);
    }
  }
  static void focusRing(ui::Painter &p, ui::Rect b, const ui::Shown &shown) {
    if (shown.focused) {
      p.dotted({b.x + 3, b.y + 3, std::max(0.0f, b.width - 6), std::max(0.0f, b.height - 6)},
               p.colors.text);
    }
  }

private:
  std::vector<ui::Element> menu_;
};

// A workspace's name, 8 units in from either side and at most kMaximum wide. The one shown stands
// on the field color with the selection along its bottom, as a tab does; one holding no windows
// has its name in the secondary color.
class WorkspaceControl : public ButtonControl {
public:
  static constexpr float kMaximum = 160;

  WorkspaceControl(bool shown, bool empty, std::vector<ui::Element> menu)
      : ButtonControl(std::move(menu)), shown_(shown), empty_(empty) {}

  ui::Size measure(const ui::Tree &tree, const ui::Node &node, ui::Constraints) const override {
    const auto &measure = tree.measurer();
    auto width = measure ? std::ceil(measure(node.element.label)) + 2 * kInset : 0;
    return {std::min(width, kMaximum), 22};
  }
  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &shown) const override {
    auto b = node.bounds;
    if (shown_ && !shown.held && !shown.pointed) {
      p.box(b, p.colors.window);
    }
    plate(p, b, shown);
    if (shown_) {
      p.box({b.x, b.y + b.height - kMark, b.width, kMark}, p.colors.selection);
    }
    auto text = fitted(p, node.element.label, b.width - 2 * kInset);
    auto ink = shown.held          ? p.colors.selectionText
               : empty_ && !shown_ ? p.colors.secondaryText
                                   : p.colors.text;
    p.text(text, b.x + (b.width - p.width(text)) / 2, b.y, b.height, ink);
    focusRing(p, b, shown);
  }

private:
  static constexpr float kInset = 8;
  static constexpr float kMark = 2;
  bool shown_, empty_;
};

// An application's own icon, or the generic one, and with `labelled`, a title after it that is cut
// to fit at most kMaximum, or a quarter of the row, so it leaves room for the rest of the bar on a
// narrow screen. Unlabelled, it is the 22-unit square an icon on the bar is.
class ApplicationControl : public ButtonControl {
public:
  static constexpr float kMaximum = 320;

  ApplicationControl(std::shared_ptr<const drawing::Icon> icon, bool labelled,
                     std::vector<ui::Element> menu)
      : ButtonControl(std::move(menu)), icon_(std::move(icon)), labelled_(labelled) {}

  ui::Size measure(const ui::Tree &tree, const ui::Node &node,
                   ui::Constraints constraints) const override {
    if (!labelled_) {
      return {22, 22};
    }
    const auto &measure = tree.measurer();
    if (!measure) {
      return {0, 22};
    }
    auto width = kPicture + 2 * kInset + kGap + std::ceil(measure(node.element.label));
    auto most =
        std::isfinite(constraints.maxWidth) ? std::floor(constraints.maxWidth / 4) : kMaximum;
    return {std::max(22.0f, std::min({width, kMaximum, most})), 22};
  }
  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &shown) const override {
    auto b = node.bounds;
    plate(p, b, shown);
    auto ink = shown.held ? p.colors.selectionText : p.colors.text;
    auto left = labelled_ ? b.x + kInset : b.x + (b.width - kPicture) / 2;
    ui::Rect cell{left, b.y + (b.height - kPicture) / 2, kPicture, kPicture};
    if (icon_) {
      p.picture(*icon_, cell, ink);
    } else if (p.pictures.application) {
      p.picture(*p.pictures.application, cell, ink);
    }
    if (labelled_) {
      auto x = left + kPicture + kGap;
      p.text(fitted(p, node.element.label, b.x + b.width - kInset - x), x, b.y, b.height, ink);
    }
    focusRing(p, b, shown);
  }

private:
  static constexpr float kPicture = 16;
  static constexpr float kInset = 3;
  static constexpr float kGap = 6;
  std::shared_ptr<const drawing::Icon> icon_;
  bool labelled_;
};

// A one-unit rule down the middle of kWidth, between groups of controls, in the color of the rule
// under the bar.
class DividerControl : public ui::Control {
public:
  static constexpr float kWidth = 9;

  // Not a separator to the tree, which accepts one only in a menu.
  ui::Role role() const override { return ui::Role::Label; }
  bool enabled(const ui::Element &) const override { return false; }
  bool focusable() const override { return false; }
  ui::Size measure(const ui::Tree &, const ui::Node &, ui::Constraints) const override {
    return {kWidth, 22};
  }
  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &) const override {
    auto b = node.bounds;
    p.box({b.x + std::floor(b.width / 2), b.y + 3, 1, b.height - 6}, p.colors.latched);
  }
};

inline ui::Element workspace(std::string key, std::string name, bool shown, bool empty,
                             ui::Action action, std::vector<ui::Element> menu) {
  ui::Element element;
  element.key = std::move(key);
  element.label = std::move(name);
  element.action = std::move(action);
  element.control = std::make_shared<const WorkspaceControl>(shown, empty, std::move(menu));
  return element;
}

inline ui::Element application(std::string key, std::string name,
                               std::shared_ptr<const drawing::Icon> icon, bool labelled,
                               ui::Action action, std::vector<ui::Element> menu = {}) {
  ui::Element element;
  element.key = std::move(key);
  element.label = std::move(name);
  element.action = std::move(action);
  element.control =
      std::make_shared<const ApplicationControl>(std::move(icon), labelled, std::move(menu));
  return element;
}

inline ui::Element divider(std::string key) {
  ui::Element element;
  element.key = std::move(key);
  element.control = std::make_shared<const DividerControl>();
  return element;
}

} // namespace desktop::shell::controls

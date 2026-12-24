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
#include <charconv>
#include <cmath>
#include <cstdint>
#include <drawing/status.h>
#include <functional>
#include <icons/controls.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <ui/control.h>
#include <ui/controls.h>
#include <ui/paint.h>
#include <utility>
#include <vector>
#include <window/clipboard.h>
#include <window/drag.h>
#include <window/status.h>

namespace desktop::shell {

// A key for what an item names, which a slash or a leading # would make a path or a placeholder.
inline std::string keyOf(std::string identifier) {
  std::ranges::replace(identifier, '/', '_');
  if (identifier.empty() || identifier.front() == '#') {
    identifier.insert(identifier.begin(), '_');
  }
  return identifier;
}

} // namespace desktop::shell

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
  // The bar's palette is flat, so focus is a rule around the whole button.
  static void focusRing(ui::Painter &p, ui::Rect b, const ui::Shown &shown) {
    if (shown.focused) {
      p.focus(b);
    }
  }

private:
  std::vector<ui::Element> menu_;
};

// The format a workspace's button drags its workspace in: the workspace's identifier, as
// Compositor.workspaces gives it, in decimal.
inline constexpr std::string_view kWorkspaceFormat = "application/x-desktop-workspace";

// The workspace a drag's items carry, if they carry one.
inline std::optional<uint32_t> draggedWorkspace(const std::vector<window::ClipboardItem> &items) {
  for (const auto &item : items) {
    uint32_t identifier = 0;
    const auto *end = item.data.data() + item.data.size();
    if (item.format == kWorkspaceFormat &&
        std::from_chars(item.data.data(), end, identifier).ptr == end) {
      return identifier;
    }
  }
  return std::nullopt;
}

// A workspace's button between a press and its release, and while another bar's workspace is
// dragged over it.
struct WorkspaceState : ui::ContextMenuState {
  float pressX = 0, pressY = 0;
  // The press became a drag of the workspace.
  bool dragged = false;
  // The pointer is over the button while the press holds it.
  bool over = false;
  // A drop here would move a workspace to this bar's output.
  bool target = false;
};

// What a workspace's button shows of its windows' statuses: a state, and for a working one how far
// along it is, if known. See services/status.md#where-it-shows.
struct Mark {
  window::StatusState state = window::StatusState::kNone;
  std::optional<float> progress;
};

// A workspace's name, 8 units in from either side and at most kMaximum wide, with a status's mark
// after it. The one shown stands on the field color with the selection along its bottom, as a tab
// does; one holding no windows has its name in the secondary color.
//
// A press dragged kDragThreshold units drags the workspace out, labeled with its name; let go
// without that, over the button, it acts as a press does. A workspace dragged from another bar is
// taken by any of this bar's buttons, which hands it to `received` to move to this bar's output;
// one dragged from this bar is already on it.
class WorkspaceControl : public ButtonControl {
public:
  static constexpr float kMaximum = 160;

  WorkspaceControl(uint32_t identifier, bool shown, bool empty, Mark mark,
                   std::vector<ui::Element> menu, std::function<void(uint32_t)> received)
      : ButtonControl(std::move(menu)), identifier_(identifier), shown_(shown), empty_(empty),
        mark_(mark), received_(std::move(received)) {}

  std::unique_ptr<ui::ControlState> created(const ui::Node &) const override {
    return std::make_unique<WorkspaceState>();
  }

  ui::Grip press(ui::Tree &, ui::Node &node, const ui::PointerPress &press) const override {
    if (auto *state = ui::stateOf<WorkspaceState>(node)) {
      state->pressX = press.x;
      state->pressY = press.y;
      state->dragged = false;
      state->over = true;
    }
    return ui::Grip::Capture;
  }
  bool drag(ui::Tree &tree, ui::Node &node, float x, float y) const override {
    auto *state = ui::stateOf<WorkspaceState>(node);
    if (!state || state->dragged) {
      return false;
    }
    if ((std::abs(x - state->pressX) >= ui::Tree::kDragThreshold) ||
        (std::abs(y - state->pressY) >= ui::Tree::kDragThreshold)) {
      state->dragged = true;
      state->over = false;
      ui::DragOut out;
      out.items = {{std::string(kWorkspaceFormat), std::to_string(identifier_)}};
      out.actions = window::kDragMove;
      out.label = node.element.label;
      out.hotspotX = state->pressX - node.bounds.x;
      out.hotspotY = state->pressY - node.bounds.y;
      tree.requestDrag(std::move(out));
      return true;
    }
    auto over = node.bounds.contains(x, y);
    return std::exchange(state->over, over) != over;
  }
  bool release(ui::Tree &, ui::Node &node, float x, float y) const override {
    auto *state = ui::stateOf<WorkspaceState>(node);
    auto pressed = state && !state->dragged && node.bounds.contains(x, y);
    if (state) {
      state->dragged = false;
      state->over = false;
    }
    if (pressed) {
      auto action = node.element.action;
      action.invoke();
    }
    return true;
  }

  uint8_t dragOver(ui::Tree &, ui::Node &node, float, float, const ui::DragOffer &offer,
                   bool &changed) const override {
    auto takes = offer.holds(kWorkspaceFormat) && !offer.own && received_ &&
                 (offer.actions & window::kDragMove);
    if (auto *state = ui::stateOf<WorkspaceState>(node)) {
      changed = std::exchange(state->target, takes) != takes || changed;
    }
    return takes ? window::kDragMove : window::kDragNone;
  }
  bool dragLeave(ui::Tree &, ui::Node &node) const override {
    auto *state = ui::stateOf<WorkspaceState>(node);
    return state && std::exchange(state->target, false);
  }
  bool drop(ui::Tree &, ui::Node &node, float, float, uint8_t action,
            std::vector<window::ClipboardItem> items) const override {
    if (auto *state = ui::stateOf<WorkspaceState>(node)) {
      state->target = false;
    }
    auto workspace = draggedWorkspace(items);
    if (!workspace || (action != window::kDragMove) || !received_) {
      return true;
    }
    auto received = received_;
    received(*workspace);
    return true;
  }

  ui::Size measure(const ui::Tree &tree, const ui::Node &node, ui::Constraints) const override {
    const auto &measure = tree.measurer();
    auto width = measure ? std::ceil(measure(node.element.label)) + 2 * kInset : 0;
    return {std::min(width, kMaximum) + marked(), 22 + tree.textGrowth()};
  }
  void paint(ui::Painter &p, const ui::Tree &tree, const ui::Node &node,
             const ui::Shown &given) const override {
    // Held while its own press captures the pointer over it, and pointed at while it is where a
    // dragged workspace would drop.
    auto shown = given;
    if (const auto *state = ui::stateOf<WorkspaceState>(node)) {
      shown.held = shown.held || ((tree.captured() == node.id) && state->over && !state->dragged);
      shown.pointed = shown.pointed || state->target;
    }
    auto b = node.bounds;
    if (shown_ && !shown.held && !shown.pointed) {
      p.box(b, p.colors.window);
    }
    plate(p, b, shown);
    if (shown_) {
      p.box({b.x, b.y + b.height - kRule, b.width, kRule}, p.colors.selection);
    }
    auto named = b.width - marked();
    auto text = fitted(p, node.element.label, named - 2 * kInset);
    auto ink = shown.held          ? p.colors.selectionText
               : empty_ && !shown_ ? p.colors.secondaryText
                                   : p.colors.text;
    p.text(text, b.x + (named - p.width(text)) / 2, b.y, b.height, ink);
    drawing::drawStatus(
        p.canvas,
        SkRect::MakeXYWH(b.x + named - kInset + kGap, b.y + (b.height - kMark) / 2, kMark, kMark),
        mark_.state, mark_.progress, ink);
    focusRing(p, b, shown);
  }

private:
  // The room the mark takes after the name.
  float marked() const { return mark_.state == window::StatusState::kNone ? 0 : kGap + kMark; }

  static constexpr float kInset = 8;
  static constexpr float kRule = 2;
  static constexpr float kMark = 12;
  static constexpr float kGap = 4;
  uint32_t identifier_;
  bool shown_, empty_;
  Mark mark_;
  std::function<void(uint32_t)> received_;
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
      return {0, 22 + tree.textGrowth()};
    }
    auto width = kPicture + 2 * kInset + kGap + std::ceil(measure(node.element.label));
    auto most =
        std::isfinite(constraints.maxWidth) ? std::floor(constraints.maxWidth / 4) : kMaximum;
    return {std::max(22.0f, std::min({width, kMaximum, most})), 22 + tree.textGrowth()};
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
    } else if (const auto *application = p.pictures.find(icons::controls::kApplication)) {
      p.picture(*application, cell, ink);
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

// `received` is given a workspace dragged here from another bar; without it, none is taken.
inline ui::Element workspace(std::string key, uint32_t identifier, std::string name, bool shown,
                             bool empty, Mark mark, ui::Action action,
                             std::vector<ui::Element> menu,
                             std::function<void(uint32_t)> received = {}) {
  ui::Element element;
  element.key = std::move(key);
  element.label = std::move(name);
  element.action = std::move(action);
  element.control = std::make_shared<const WorkspaceControl>(identifier, shown, empty, mark,
                                                             std::move(menu), std::move(received));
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

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What interrupts a person
 *   Desktop Shell
 **********************************************************/
#pragma once
#include "bar.h"
#include "items.h"
#include "statuses.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <utility>
#include <vector>
#include <window/status.h>

// The toast: what a time-critical status shows over whatever a person is doing
// (services/status.md#the-toast). Which statuses it shows, and its view, unlocked and over the lock
// screen. Nothing here talks to the compositor, so it is tested on the build machine.
namespace desktop::shell {

// The most programs a toast shows at once. The rest are in the list of statuses.
inline constexpr size_t kMostToasts = 3;

// Which of `statuses`, which are ranked, the toast shows: the time-critical ones, newest first, one
// for each program.
inline std::vector<Reported> toastsOf(const std::vector<Reported> &statuses) {
  std::vector<Reported> shown;
  auto programOf = [](const Reported &each) -> const std::string & {
    return each.application.empty() ? each.item : each.application;
  };
  for (const auto &each : statuses) {
    if (each.status.state != window::StatusState::kCritical || shown.size() == kMostToasts) {
      break;
    }
    if (std::ranges::none_of(shown, [&](const Reported &other) {
          return !programOf(each).empty() && programOf(other) == programOf(each);
        })) {
      shown.push_back(each);
    }
  }
  return shown;
}

// A status the toast shows, the name of its program or item, and its picture: the program's icon,
// or null for the generic one, or for an item whose picture is one the bar draws itself, that.
struct Toast {
  Reported reported;
  std::string name;
  std::shared_ptr<const drawing::Icon> picture;
  bar::Icon icon;
};

// What a status is about in words, which is all a locked display shows of it, and what stands for a
// line it does not have.
inline std::string_view kindName(window::StatusKind kind) {
  switch (kind) {
  case window::StatusKind::kOther:
    break;
  case window::StatusKind::kCall:
    return "Incoming call";
  case window::StatusKind::kAlarm:
    return "Alarm";
  }
  return "Needs you now";
}

// What a person does with a toast. Its body goes to the window or opens the item's menu.
struct ToastHooks {
  std::weak_ptr<bool> owner;
  std::function<void(const Reported &)> show;
  std::function<void(const Reported &, const std::string &action)> answer;
  std::function<void(const Reported &)> dismiss;
};

namespace controls {

// A toast's text: the name over its line, which takes up to kMostLines. Pressing it is choosing the
// status.
class ToastControl : public ButtonControl {
public:
  ToastControl(std::string name, std::string line)
      : ButtonControl({}), name_(std::move(name)), line_(std::move(line)) {}

  ui::Size measure(const ui::Tree &tree, const ui::Node &,
                   ui::Constraints constraints) const override {
    const auto &measure = tree.measurer();
    auto lines =
        measure && std::isfinite(constraints.maxWidth)
            ? ui::wrapLines(line_, std::max(0.0f, constraints.maxWidth - 2 * kInset), measure)
                  .size()
            : 1;
    return {0, static_cast<float>(1 + std::clamp<size_t>(lines, 1, kMostLines)) *
                   (kRow + tree.textGrowth())};
  }
  void paint(ui::Painter &p, const ui::Tree &tree, const ui::Node &node,
             const ui::Shown &shown) const override {
    auto b = node.bounds;
    plate(p, b, shown);
    auto ink = shown.held ? p.colors.selectionText : p.colors.text;
    auto left = b.x + kInset;
    auto room = std::max(0.0f, b.width - 2 * kInset);
    auto row = kRow + tree.textGrowth();
    p.text(fitted(p, name_, room), left, b.y, row, shown.held ? ink : p.colors.secondaryText);
    auto lines = ui::wrapLines(line_, room, [&](std::string_view part) { return p.width(part); });
    for (size_t index = 0; index < std::min(lines.size(), kMostLines); ++index) {
      // The last line there is room for has the rest, cut to fit.
      auto text = index + 1 == kMostLines
                      ? std::string(std::string_view(line_).substr(
                            static_cast<size_t>(lines[index].data() - line_.data())))
                      : std::string(lines[index]);
      p.text(fitted(p, std::move(text), room), left, b.y + static_cast<float>(index + 1) * row, row,
             ink);
    }
    focusRing(p, b, shown);
  }

  static constexpr size_t kMostLines = 2;

private:
  static constexpr float kRow = 18;
  static constexpr float kInset = 4;
  std::string name_;
  std::string line_;
};

// A cross that closes what it is on.
class CloseControl : public ButtonControl {
public:
  CloseControl() : ButtonControl({}) {}

  ui::Size measure(const ui::Tree &, const ui::Node &, ui::Constraints) const override {
    return {kSize, kSize};
  }
  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &shown) const override {
    auto b = node.bounds;
    b.height = std::min(b.height, kSize);
    plate(p, b, shown);
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor(drawing::opaque(shown.held ? p.colors.selectionText : p.colors.text));
    paint.setStrokeWidth(1.5f);
    auto x = b.x + b.width / 2;
    auto y = b.y + b.height / 2;
    p.canvas.drawLine(x - kArm, y - kArm, x + kArm, y + kArm, paint);
    p.canvas.drawLine(x - kArm, y + kArm, x + kArm, y - kArm, paint);
    focusRing(p, b, shown);
  }

private:
  static constexpr float kSize = 22;
  static constexpr float kArm = 3.5f;
};

// A one-unit rule across the column it is in, between one toast and the next.
class RuleControl : public ui::Control {
public:
  // Not a separator to the tree, which accepts one only in a menu.
  ui::Role role() const override { return ui::Role::Label; }
  bool enabled(const ui::Element &) const override { return false; }
  bool focusable() const override { return false; }
  ui::Size measure(const ui::Tree &, const ui::Node &, ui::Constraints) const override {
    return {0, 1};
  }
  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &) const override {
    p.box(node.bounds, p.colors.latched);
  }
};

} // namespace controls

// The toast's surface, before its padding is taken from it.
inline constexpr float kToastWidth = 340;

// One status's part of the toast, keyed as its row in the list is: its picture, its text, a cross
// that dismisses it, and its buttons below; or on a `locked` display, only its kind and Dismiss.
inline ui::Element toastView(const Toast &toast, bool locked, const ToastHooks &hooks,
                             const std::function<float(std::string_view)> &measure) {
  const auto &status = toast.reported.status;
  auto calling = [&](std::function<void(const Reported &)> hook) {
    return ui::Action{hooks.owner, [hook = std::move(hook), reported = toast.reported] {
                        if (hook) {
                          hook(reported);
                        }
                      }};
  };
  auto dismiss = calling(hooks.dismiss);

  auto glyph = toast.icon.picture == bar::Picture::None
                   ? controls::application("picture", toast.name, toast.picture, false, {})
                   : ui::icon("picture", glyphOf(toast.icon.picture), toast.name, {},
                              toast.icon.value, supplyOf(toast.icon.supply));
  auto line = locked || status.line.empty() ? std::string(kindName(status.kind)) : status.line;
  ui::Element text;
  text.key = "text";
  text.label = toast.name + ": " + line;
  text.control = std::make_shared<const controls::ToastControl>(toast.name, std::move(line));
  if (!locked) {
    text.action = calling(hooks.show);
  }
  std::vector<ui::Element> head{std::move(glyph), std::move(text)};
  std::vector<ui::Element> buttons;
  if (locked) {
    buttons.push_back(ui::button("dismiss", "Dismiss", dismiss));
  } else {
    ui::Element close;
    close.key = "close";
    close.label = "Dismiss";
    close.tooltip = "Dismiss";
    close.action = dismiss;
    close.control = std::make_shared<const controls::CloseControl>();
    head.push_back(std::move(close));
    for (const auto &action : status.actions) {
      buttons.push_back(ui::button(
          "action-" + action.id, action.title,
          {hooks.owner, [answer = hooks.answer, reported = toast.reported, id = action.id] {
             if (answer) {
               answer(reported, id);
             }
           }}));
    }
  }

  std::vector<ui::Element> rows{ui::row("head", std::move(head), {.gap = 6, .alignTop = true})};
  if (!buttons.empty()) {
    // Side by side at the right where they fit, as a dialog's are, and otherwise one to a row.
    constexpr float kGap = 6;
    constexpr float kButtonSides = 16;
    constexpr float kButtonLeast = 72;
    float width = -kGap;
    for (const auto &button : buttons) {
      width += kGap + std::max(kButtonLeast,
                               measure ? std::ceil(measure(button.label)) + kButtonSides : 0);
    }
    if (width <= kToastWidth - 2 * kPadding) {
      buttons.insert(buttons.begin(), ui::spacer("before"));
      rows.push_back(ui::row("buttons", std::move(buttons), {.gap = kGap}));
    } else {
      for (auto &button : buttons) {
        button.width = ui::fill();
      }
      rows.push_back(ui::column("buttons", std::move(buttons)));
    }
  }
  return ui::column(toast.reported.key(), std::move(rows), {.gap = 6});
}

// Every toast, one above another, newest first, and `notice`, what a bar item announced for a
// moment, below them, since it is shown in the same place.
inline ui::Element toastsView(const std::vector<Toast> &toasts, bool locked,
                              const ToastHooks &hooks,
                              const std::function<float(std::string_view)> &measure,
                              std::optional<ui::Element> notice = std::nullopt) {
  std::vector<ui::Element> parts;
  auto add = [&](ui::Element part) {
    if (!parts.empty()) {
      ui::Element rule;
      rule.key = "rule-" + std::to_string(parts.size());
      rule.control = std::make_shared<const controls::RuleControl>();
      parts.push_back(std::move(rule));
    }
    parts.push_back(std::move(part));
  };
  for (const auto &toast : toasts) {
    add(toastView(toast, locked, hooks, measure));
  }
  if (notice) {
    add(std::move(*notice));
  }
  return ui::column("toasts", std::move(parts), {.gap = 8});
}

// How tall the toast is, laid out as its surface lays it out.
inline float toastsHeight(const ui::Element &content,
                          const std::function<float(std::string_view)> &measure, float growth) {
  if (content.children.empty()) {
    return 0;
  }
  ui::Tree tree;
  tree.measure(measure);
  tree.textGrowth(growth);
  tree.update(content);
  tree.layout(kToastWidth, 1000, kPadding);
  const auto *last = tree.find(content.key + '/' + content.children.back().key);
  return last ? std::ceil(last->bounds.y + last->bounds.height + kPadding) : 100;
}

// The one of `toasts` that holds the control `focus`, or null.
inline const Toast *toastAt(const std::vector<Toast> &toasts, const ui::Id &focus) {
  auto found = std::ranges::find_if(toasts, [&](const Toast &toast) {
    return ("/" + focus + "/").contains("/" + toast.reported.key() + "/");
  });
  return found == toasts.end() ? nullptr : &*found;
}

// The control of `toasts`, of which there is one, that the keyboard starts on: the newest one's
// first button, or its text if it has none.
inline ui::Id firstControl(const std::vector<Toast> &toasts) {
  const auto &first = toasts.front().reported;
  const auto &actions = first.status.actions;
  return first.key() + (actions.empty() ? "/head/text" : "/buttons/action-" + actions.front().id);
}

// The arrangement of the toast's controls: what is where, but not what the lines say, so that a
// call counting its seconds does not change it. A press soon after it changed may have been meant
// for what was there before.
inline std::string arrangementOf(const std::vector<Toast> &toasts) {
  std::string arrangement;
  for (const auto &toast : toasts) {
    arrangement += toast.reported.key() + '\n';
    for (const auto &action : toast.reported.status.actions) {
      arrangement += ' ' + action.id + ' ' + action.title + '\n';
    }
  }
  return arrangement;
}

} // namespace desktop::shell

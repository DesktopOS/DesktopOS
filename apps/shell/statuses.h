/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What programs say they are doing, on the bar
 *   Desktop Shell
 **********************************************************/
#pragma once
#include "bar.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <drawing/status.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <ui/control.h>
#include <ui/controls.h>
#include <utility>
#include <vector>
#include <window/status.h>

// The statuses windows and bar items report (services/status.md): which are most urgent, what the
// bar and the workspaces' buttons show of them, and the list the bar's mark opens. Nothing here
// talks to the compositor, so it is tested on the build machine.
namespace desktop::shell {

// A window's status, as Compositor.statuses lists it, and the name of the workspace it is in; or a
// bar item's, which has no window or workspace, and is always `shown`, since the item's icon has
// its mark.
struct Reported {
  uint32_t window = 0;
  // The item's key (Item::service), or empty for a window's.
  std::string item;
  std::string application;
  std::string title;
  uint32_t workspace = 0;
  std::string place;
  // Whether it can be seen now.
  bool shown = false;
  uint64_t serial = 0;
  uint64_t since = 0;
  window::Status status;

  bool operator==(const Reported &) const = default;

  // The key of its row in the list.
  std::string key() const {
    return "status-" + (item.empty() ? std::to_string(window) : keyOf(item));
  }
};

// Most urgent first, and of those as urgent, the newest.
inline void rankStatuses(std::vector<Reported> &statuses) {
  std::ranges::stable_sort(statuses, [](const Reported &left, const Reported &right) {
    return left.status.state != right.status.state ? left.status.state > right.status.state
                                                   : left.since > right.since;
  });
}

// The mark one place shows for several statuses, and how many of them ask for a person.
struct Summary {
  window::StatusState state = window::StatusState::kNone;
  std::optional<float> progress;
  unsigned waiting = 0;

  bool operator==(const Summary &) const = default;

  // `each` counts, in order of urgency.
  void add(const Reported &each) {
    if (state == window::StatusState::kNone) {
      state = each.status.state;
      progress = each.status.progress;
    }
    waiting += window::asksForPerson(each.status.state);
  }
};

// What the bar shows of `statuses`, which are ranked: those that cannot be seen, and wherever they
// are, those that ask for a person.
inline Summary summarize(const std::vector<Reported> &statuses) {
  Summary summary;
  for (const auto &each : statuses) {
    if (!each.shown || window::asksForPerson(each.status.state)) {
      summary.add(each);
    }
  }
  return summary;
}

// What a workspace's button shows of `statuses`, which are ranked: those in it that cannot be seen.
inline Summary summarize(const std::vector<Reported> &statuses, uint32_t workspace) {
  Summary summary;
  for (const auto &each : statuses) {
    if (!each.shown && each.workspace == workspace) {
      summary.add(each);
    }
  }
  return summary;
}

// Where the status key goes from the window `current`, or from the bar item `item` whose menu is
// open, if any: from one of `statuses`, which are ranked, to the one after it, and from the last,
// or from anywhere else, to the first. Null with none to go to but the current one itself.
inline const Reported *nextStatus(const std::vector<Reported> &statuses, uint32_t current,
                                  const std::string &item = {}) {
  auto here = [&](const Reported &each) {
    return item.empty() ? each.item.empty() && each.window == current : each.item == item;
  };
  auto at = std::ranges::find_if(statuses, here);
  auto next = at == statuses.end() || at + 1 == statuses.end() ? statuses.begin() : at + 1;
  return next == statuses.end() || here(*next) ? nullptr : &*next;
}

namespace controls {

// How large a mark is drawn on the bar.
inline constexpr float kStatusMark = 12;

inline void paintStatus(ui::Painter &p, ui::Rect where, window::StatusState state,
                        std::optional<float> progress, uint32_t ink) {
  drawing::drawStatus(p.canvas, SkRect::MakeXYWH(where.x, where.y, where.width, where.height),
                      state, progress, ink);
}

// The bar's own mark: the summary's, and after it how many ask for a person, when any do.
class StatusControl : public ButtonControl {
public:
  explicit StatusControl(Summary summary) : ButtonControl({}), summary_(std::move(summary)) {}

  ui::Size measure(const ui::Tree &tree, const ui::Node &node, ui::Constraints) const override {
    const auto &measure = tree.measurer();
    auto text = measure && summary_.waiting ? kGap + std::ceil(measure(count())) : 0;
    return {2 * kInset + kStatusMark + text, 22 + tree.textGrowth()};
  }
  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &shown) const override {
    auto b = node.bounds;
    plate(p, b, shown);
    auto ink = shown.held ? p.colors.selectionText : p.colors.text;
    paintStatus(p, {b.x + kInset, b.y + (b.height - kStatusMark) / 2, kStatusMark, kStatusMark},
                summary_.state, summary_.progress, ink);
    if (summary_.waiting) {
      p.text(count(), b.x + kInset + kStatusMark + kGap, b.y, b.height, ink);
    }
    focusRing(p, b, shown);
  }

private:
  static constexpr float kInset = 5;
  static constexpr float kGap = 4;
  std::string count() const { return std::to_string(summary_.waiting); }
  Summary summary_;
};

// A row of the list, as a menu's is: the mark in the gutter, the line, and at the right where the
// window is, each cut to fit.
class StatusRowControl : public ui::Control {
public:
  explicit StatusRowControl(Reported reported) : reported_(std::move(reported)) {}

  ui::Role role() const override { return ui::Role::MenuItem; }
  ui::Size measure(const ui::Tree &tree, const ui::Node &, ui::Constraints) const override {
    return {0, ui::MenuMetrics::kRow + tree.textGrowth()};
  }
  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &shown) const override {
    auto b = node.bounds;
    auto selected = shown.available && shown.focused;
    if (selected) {
      p.box(b, p.colors.selection);
    }
    auto ink = selected ? p.colors.selectionText : p.colors.text;
    paintStatus(p, {b.x + 4, b.y + (b.height - kStatusMark) / 2, kStatusMark, kStatusMark},
                reported_.status.state, reported_.status.progress, ink);
    auto left = b.x + ui::MenuMetrics::kGutter;
    auto room = b.x + b.width - kRight - left;
    // The place takes no more than two fifths, so a long title leaves the line readable.
    auto place = fitted(p, placeOf(reported_), std::floor(room * 2 / 5));
    auto placed = p.width(place);
    p.text(fitted(p, node.element.label, room - placed - (placed > 0 ? kBetween : 0)), left, b.y,
           b.height, ink);
    p.text(place, b.x + b.width - kRight - placed, b.y, b.height,
           selected ? ink : p.colors.secondaryText);
  }

  // Its title, and its workspace if the workspaces are named.
  static std::string placeOf(const Reported &reported) {
    return reported.place.empty()   ? reported.title
           : reported.title.empty() ? reported.place
                                    : reported.title + " \u00b7 " + reported.place;
  }

  static constexpr float kRight = 4;
  static constexpr float kBetween = 20;

private:
  Reported reported_;
};

} // namespace controls

// The state in words, for a status with no line.
inline std::string_view stateName(window::StatusState state) {
  switch (state) {
  case window::StatusState::kNone:
    break;
  case window::StatusState::kWorking:
    return "Working";
  case window::StatusState::kNew:
    return "New";
  case window::StatusState::kFailed:
    return "Failed";
  case window::StatusState::kWaiting:
    return "Waiting for you";
  case window::StatusState::kCritical:
    return "Needs you now";
  }
  return "";
}

// What a status says: its line, or its state in words.
inline std::string lineOf(const window::Status &status) {
  return status.line.empty() ? std::string(stateName(status.state)) : status.line;
}

// The bar's mark, or nothing where there is nothing to report. Its tooltip is the most urgent
// status it stands for.
inline std::optional<ui::Element> statusMark(const std::vector<Reported> &statuses,
                                             ui::Action pressed) {
  auto summary = summarize(statuses);
  if (summary.state == window::StatusState::kNone) {
    return std::nullopt;
  }
  auto first = std::ranges::find_if(statuses, [](const Reported &each) {
    return !each.shown || window::asksForPerson(each.status.state);
  });
  ui::Element element;
  element.key = "statuses";
  element.label = "Status";
  element.action = std::move(pressed);
  element.control = std::make_shared<const controls::StatusControl>(summary);
  element.tooltip = lineOf(first->status) + "\n" + first->title + "\nGo there (Super+;)";
  return element;
}

// The list the bar's mark opens: a row for each of `statuses`, which are ranked, each choosing its
// window through `chosen`.
inline ui::Element statusList(const std::vector<Reported> &statuses, std::weak_ptr<bool> owner,
                              std::function<void(const Reported &)> chosen, ui::Action dismiss) {
  std::vector<ui::Element> rows;
  for (const auto &each : statuses) {
    ui::Element row;
    row.key = each.key();
    row.label = lineOf(each.status);
    row.action = {owner, [chosen, each] {
                    if (chosen) {
                      chosen(each);
                    }
                  }};
    row.control = std::make_shared<const controls::StatusRowControl>(each);
    rows.push_back(std::move(row));
  }
  return ui::menu("statuses", std::move(rows), std::move(dismiss));
}

// The size the list opens at: as wide as its widest row within limits, and as tall as its rows,
// which scroll past kStatusesHeight.
inline constexpr float kStatusesMinimumWidth = 260;
inline constexpr float kStatusesMaximumWidth = 480;
inline constexpr float kStatusesHeight = 360;

inline std::pair<float, float> statusListSize(const std::vector<Reported> &statuses,
                                              const std::function<float(std::string_view)> &measure,
                                              float growth) {
  float width = 0;
  if (measure) {
    for (const auto &each : statuses) {
      width = std::max(width, measure(lineOf(each.status)) + controls::StatusRowControl::kBetween +
                                  measure(controls::StatusRowControl::placeOf(each)));
    }
  }
  width = std::ceil(width) + ui::MenuMetrics::kGutter + controls::StatusRowControl::kRight +
          2 * ui::MenuMetrics::kInset;
  auto height = 2 * ui::MenuMetrics::kInset +
                static_cast<float>(statuses.size()) * (ui::MenuMetrics::kRow + growth);
  return {std::clamp(width, kStatusesMinimumWidth, kStatusesMaximumWidth),
          std::min(height, kStatusesHeight)};
}

} // namespace desktop::shell

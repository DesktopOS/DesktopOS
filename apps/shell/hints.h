/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Keyboard hints
 *   Desktop Shell
 **********************************************************/
#pragma once
#include <algorithm>
#include <cmath>
#include <description/node.h>
#include <string>
#include <string_view>
#include <vector>

// Keyboard hints: a label over each control of the focused window a person could press or type
// into, which typing the label activates or focuses, read over automation
// (library/automation/README.md). Choosing the controls and their labels, and narrowing them as
// letters are typed, is here, apart from drawing and the window, so it is tested on the build
// machine. See apps/shell/README.md#keyboard-hints.
namespace desktop::shell::hints {

// The letters labels are made of, the home row first, as fingers rest on it.
inline constexpr std::string_view kLetters = "asdfghjklqwertyuiopzxcvbnm";

// One control a label stands over: its path, what typing its label asks of it, the part of it in
// view in its window's logical units, and its label.
struct Hint {
  std::string path;
  description::Action action = description::Action::Activate;
  description::Area area;
  std::string label;
};

// What typing a control's label asks of it: to be activated as a press would, for one a press
// acts on; to take focus, for one that is typed into or moved with the keys, as a field, a slider
// or a table is; or nothing, for a container, a label or anything disabled or out of view.
inline bool target(const description::Node &node, description::Action &action) {
  using description::Action;
  using description::Role;
  if (!node.enabled || node.shown.empty()) {
    return false;
  }
  switch (node.role) {
  case Role::TextField:
  case Role::SpinBox:
  case Role::Slider:
  case Role::Table:
  case Role::Tabs:
    action = Action::Focus;
    return node.takes(Action::Focus);
  default:
    action = Action::Activate;
    return node.takes(Action::Activate);
  }
}

// `count` labels, all the same length so none begins another: one letter each while there are no
// more than there are letters, and two after that, as many as two letters make.
inline std::vector<std::string> labels(size_t count) {
  std::vector<std::string> made;
  if (count <= kLetters.size()) {
    for (size_t index = 0; index < count; ++index) {
      made.emplace_back(1, kLetters[index]);
    }
    return made;
  }
  for (size_t first = 0; first < kLetters.size() && made.size() < count; ++first) {
    for (size_t second = 0; second < kLetters.size() && made.size() < count; ++second) {
      made.push_back({kLetters[first], kLetters[second]});
    }
  }
  return made;
}

// The controls of a window's tree to label, in reading order, top to bottom and then left to right
// along each line, with their labels. Past the most two letters can label, the rest have none and
// are left out.
inline std::vector<Hint> hintsFor(const description::Node &root) {
  std::vector<Hint> found;
  auto visit = [&](auto &&self, const description::Node &node) -> void {
    description::Action action;
    if (target(node, action)) {
      found.push_back({node.path, action, node.shown, {}});
    }
    for (const auto &child : node.children) {
      self(self, child);
    }
  };
  visit(visit, root);
  // A line is the height of a row of controls, so controls side by side that differ a little in
  // height read left to right.
  constexpr float kLine = 16;
  std::stable_sort(found.begin(), found.end(), [](const Hint &a, const Hint &b) {
    auto lineA = std::floor(a.area.y / kLine), lineB = std::floor(b.area.y / kLine);
    return lineA != lineB ? lineA < lineB : a.area.x < b.area.x;
  });
  auto made = labels(found.size());
  found.resize(made.size());
  for (size_t index = 0; index < found.size(); ++index) {
    found[index].label = std::move(made[index]);
  }
  return found;
}

// What typing `typed` has narrowed the hints to: the one it names, or else how many labels begin
// with it, zero when it names none.
struct Narrowed {
  const Hint *chosen = nullptr;
  size_t matching = 0;
};
inline Narrowed narrow(const std::vector<Hint> &hints, std::string_view typed) {
  Narrowed result;
  for (const auto &hint : hints) {
    if (hint.label == typed) {
      result.chosen = &hint;
    }
    if (hint.label.starts_with(typed)) {
      ++result.matching;
    }
  }
  return result;
}
} // namespace desktop::shell::hints

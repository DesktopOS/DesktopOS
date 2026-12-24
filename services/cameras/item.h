/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The camera on the bar
 *   Desktop Camera Service
 **********************************************************/
#pragma once
#include <algorithm>
#include <bar/item.h>
#include <string>
#include <utility>
#include <vector>

// The bar's camera, which is there while a program uses one and names it. Tested on the build
// machine. See drivers/camera.md#on-the-bar.
namespace desktop::cameras {

struct Use {
  // The program, as Provider.connect names it: a name, or a path for an installed application.
  std::string program;
  std::string camera;

  bool operator==(const Use &) const = default;
};

// A program's name as a person knows it.
inline std::string nameOf(const std::string &program) {
  auto slash = program.rfind('/');
  auto name = (slash == std::string::npos) ? program : program.substr(slash + 1);
  return name.empty() ? "The system" : name;
}

// What the bar shows for `uses`, or once they are over, for the `last` ones while it is
// `lingering`.
inline bar::State stateOf(const std::vector<Use> &uses, const std::vector<Use> &last,
                          bool lingering) {
  bar::State state;
  const auto &shown = uses.empty() ? last : uses;
  if (shown.empty() || (uses.empty() && !lingering)) {
    return state;
  }

  // A program with several connections, as a browser has, is named once for each camera.
  std::vector<Use> named;
  std::vector<std::string> programs;
  for (const auto &use : shown) {
    Use one{nameOf(use.program), use.camera};
    if (std::ranges::find(named, one) == named.end()) {
      named.push_back(one);
    }
    if (std::ranges::find(programs, one.program) == programs.end()) {
      programs.push_back(one.program);
    }
  }

  std::string list;
  for (const auto &program : programs) {
    list += (list.empty() ? "" : ", ") + program;
  }
  state.shown = true;
  state.name = "Camera";
  state.icon.picture = bar::Picture::Camera;
  state.tooltip = (uses.empty() ? "Camera was used by " : "Camera in use by ") + list;
  state.popup = bar::Popup::Menus;
  bar::Menu menu{"uses", {}, 0, 0};
  for (size_t index = 0; index < named.size(); ++index) {
    menu.entries.push_back(bar::Entry::action("use-" + std::to_string(index), named[index].program,
                                              false, bar::Mark::None, named[index].camera));
  }
  state.menus = {std::move(menu)};
  return state;
}
} // namespace desktop::cameras

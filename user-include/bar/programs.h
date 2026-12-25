/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Programs an item names
 *   Desktop Bar Library
 **********************************************************/
#pragma once
#include <algorithm>
#include <string>
#include <vector>

// Names for the programs an item says are using something, such as a camera or a microphone.
namespace desktop::bar {

// A program's name as a person knows it, from what Provider.connect names it: a name, or a path for
// an installed application.
inline std::string programName(const std::string &program) {
  auto slash = program.rfind('/');
  auto name = (slash == std::string::npos) ? program : program.substr(slash + 1);
  return name.empty() ? "The system" : name;
}

// Each of `programs` once, in order, as a person knows them: "Chromium, Camera".
inline std::string programNames(const std::vector<std::string> &programs) {
  std::vector<std::string> named;
  std::string list;
  for (const auto &program : programs) {
    auto name = programName(program);
    if (std::ranges::find(named, name) == named.end()) {
      list += (list.empty() ? "" : ", ") + name;
      named.push_back(std::move(name));
    }
  }
  return list;
}
} // namespace desktop::bar

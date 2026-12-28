/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Passing a terminal from one program to another
 *   SSH Server
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// How SshSession passes the terminal at the other end of a connection from the shell to a second
// program, so that nothing the shell wrote there types for it: a terminal can be asked questions,
// has modes that make it report things, and answers in what looks like typing. Kept apart from the
// connection, so it is tested on the build machine. See services/ssh.md#a-second-terminal.
namespace desktop::ssh {

// Ends a sequence left unfinished, and turns off the modes that change what keys send or make the
// terminal report something: application cursor keys and keypad, mouse and focus reports,
// bracketed paste, extended keys, and reports of its size and colors. The margins, origin mode and
// insert mode go too. The cursor stays, as kRestored puts it back.
inline constexpr std::string_view kQuiet =
    "\x18\33\\\33"
    "7\33[r\33[?6l\33[4l\33[?1l\33>\33[?7h"
    "\33[?1000l\33[?1002l\33[?1003l\33[?1004l\33[?1005l\33[?1006l\33[?1015l\33[?1016l"
    "\33[?2004l\33[?2026l\33[?2031l\33[?2048l\33[>4;0m\33[=0;1u";
inline constexpr std::string_view kRestored = "\33"
                                              "8\33[0m\33(B\x0f\33[?25h";

// What is written once the second program is done: the first screen again, wherever that left it.
inline constexpr std::string_view kReturned = "\x18\33\\\33[?1047l";

// Waits for the terminal to have answered all it was asked. A terminal answers in order, so once it
// has answered where its cursor is, having been moved about since, what came before is behind. The
// places are chosen at random, enough of them that a program cannot have had the terminal answer
// the same beforehand.
class Settling {
public:
  // A terminal of `rows` by `columns`, and where random numbers come from.
  Settling(unsigned rows, unsigned columns, std::function<uint32_t()> random)
      : rows_(std::min(rows, 1000u)), columns_(std::min(columns, 1000u)),
        random_(std::move(random)) {}

  // Whether the terminal is large enough to ask.
  bool possible() const { return rows_ * columns_ >= kFewestCells; }

  // What asks. Any of the asks may be answered, so a lost one is asked again.
  std::string ask() {
    std::string text(kQuiet);
    std::string expected;
    for (uint64_t chosen = 1; chosen < kChoices; chosen *= rows_ * columns_) {
      auto place = std::to_string(1 + below(rows_)) + ";" + std::to_string(1 + below(columns_));
      text += "\33[" + place + "H\33[6n";
      expected += "\33[" + place + "R";
    }
    expected_.push_back(std::move(expected));
    return text.append(kRestored);
  }

  // Takes what the terminal sent, and says whether it has now answered: all of one ask, with
  // nothing between. None of it is anyone's to read.
  bool hear(std::string_view bytes) {
    heard_.append(bytes);
    size_t longest = 0;
    for (const auto &expected : expected_) {
      if (heard_.contains(expected)) {
        return true;
      }
      longest = std::max(longest, expected.size());
    }
    if (heard_.size() > longest) {
      heard_.erase(0, heard_.size() - longest);
    }
    return false;
  }

private:
  // How many ways an ask can come out, at least, and the cells of the smallest terminal asked.
  static constexpr uint64_t kChoices = uint64_t{1} << 40;
  static constexpr unsigned kFewestCells = 16;

  unsigned below(unsigned limit) { return random_() % limit; }

  unsigned rows_;
  unsigned columns_;
  std::function<uint32_t()> random_;
  std::vector<std::string> expected_;
  std::string heard_;
};
} // namespace desktop::ssh

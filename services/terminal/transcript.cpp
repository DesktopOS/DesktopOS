/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Terminal's text is kept as
 *   Desktop Core Program
 **********************************************************/
#include "screen.h"
#include <algorithm>
#include <text/utf8.h>
#include <utility>

namespace desktop::terminal {
namespace {
// The most of it that is kept, the newest. Ten thousand long rows in many colors come to less.
constexpr size_t kLongestTranscript = 8 * 1000 * 1000;
} // namespace

// Each line begins and ends in the default colors, so that the oldest can be left out.
std::string Screen::transcript() const {
  const auto &cells = primary_ ? primary_->cells : cells_;
  const auto &wrapped = primary_ ? primary_->wrapped : wrapped_;
  const auto &history = primary_ ? primary_->history : history_;
  const auto &commands = primary_ ? primary_->commands : commands_;
  const auto &blocks = primary_ ? primary_->blocks : blocks_;
  const auto columns = primary_ ? primary_->columns : columns_;
  const auto rows = primary_ ? primary_->rows : rows_;

  const auto oldest = retired_ - history.size();
  auto rowOf = [&](uint64_t line) -> std::pair<const Cell *, uint32_t> {
    if (line < retired_) {
      const auto &kept = history[static_cast<size_t>(line - oldest)].cells;
      return {kept.data(), static_cast<uint32_t>(kept.size())};
    }
    return {cells.data() + static_cast<size_t>(line - retired_) * columns, columns};
  };
  auto wraps = [&](uint64_t line) {
    return line < retired_ ? history[static_cast<size_t>(line - oldest)].wrapped
                           : bool(wrapped[static_cast<size_t>(line - retired_)]);
  };
  // How much of a line is not blank, from its start.
  auto writtenIn = [&](uint64_t line) {
    auto [cell, width] = rowOf(line);
    while (width && cell[width - 1] == Cell{}) {
      --width;
    }
    return width;
  };

  auto end = retired_ + rows;
  while (end > oldest && !writtenIn(end - 1)) {
    --end;
  }
  if (!blocks.empty()) {
    end = std::max(end, blocks.back().end());
  }
  // The prompt it is at is for the next shell to write, unless something has been typed there.
  auto known = commands.size();
  if (known && !commands.back().output) {
    const auto &input = commands.back().input;
    auto typed = false;
    for (auto line = input.line; line < end && !typed; ++line) {
      typed = writtenIn(line) > (line == input.line ? input.column : 0);
    }
    if (!typed) {
      end = std::min(end, commands.back().prompt.line);
      --known;
    }
  }

  // The shell's marks (services/terminal.md#shell-integration), in the order they were written.
  std::vector<std::pair<Point, std::string>> marks;
  for (size_t index = 0; index < known; ++index) {
    const auto &command = commands[index];
    marks.emplace_back(command.prompt, "\33]133;A\33\\");
    marks.emplace_back(command.input, "\33]133;B\33\\");
    if (command.output) {
      marks.emplace_back(*command.output, "\33]133;C\33\\");
    }
    if (command.end) {
      auto finished = std::string("\33]133;D");
      if (command.status) {
        finished += ";" + std::to_string(*command.status);
        if (!durationText(command.milliseconds).empty()) {
          finished += ";duration=" + std::to_string(command.milliseconds);
        }
      }
      marks.emplace_back(*command.end, finished + "\33\\");
    }
  }

  auto colored = [](std::string &into, uint32_t ink, unsigned plain, unsigned bright) {
    if (ink == kDefaultInk) {
      return;
    }
    if (ink & kPaletteInk) {
      auto entry = ink & 0xf;
      into += ";" + std::to_string(entry < 8 ? plain + entry : bright + entry - 8);
      return;
    }
    into += ";" + std::to_string(plain + 8) + ";2;" + std::to_string((ink >> 16) & 0xff) + ";" +
            std::to_string((ink >> 8) & 0xff) + ";" + std::to_string(ink & 0xff);
  };
  // An underline's color has no short form for a palette entry.
  auto underlined = [&colored](std::string &into, uint32_t ink) {
    if (ink & kPaletteInk) {
      into += ";58;5;" + std::to_string(ink & 0xf);
    } else {
      colored(into, ink, 50, 50);
    }
  };
  auto pen = [&](const Cell &cell) {
    std::string codes = "\33[0";
    codes += cell.bold ? ";1" : "";
    codes += cell.dim ? ";2" : "";
    codes += cell.italic ? ";3" : "";
    if (cell.underline != Underline::kNone) {
      codes += ";4:" + std::to_string(static_cast<unsigned>(cell.underline));
    }
    codes += cell.reverse ? ";7" : "";
    codes += cell.struck ? ";9" : "";
    colored(codes, cell.foreground, 30, 90);
    colored(codes, cell.background, 40, 100);
    if (cell.underlineInk) {
      underlined(codes, underlineInks_[cell.underlineInk]);
    }
    return codes + "m";
  };
  auto alike = [](const Cell &one, const Cell &other) {
    return one.foreground == other.foreground && one.background == other.background &&
           one.underline == other.underline && one.underlineInk == other.underlineInk &&
           one.bold == other.bold && one.dim == other.dim && one.italic == other.italic &&
           one.struck == other.struck && one.reverse == other.reverse;
  };

  std::vector<std::string> lines;
  size_t next = 0;
  auto table = blocks.begin();
  for (auto line = oldest; line < end; ++line) {
    std::string text;
    if (table != blocks.end() && line >= table->first && line < end) {
      // A table as the pieces it came in, which end the lines it is on. What a command says of
      // something other than a file, such as a process, is not true of anything after a restart.
      for (; next < marks.size() && marks[next].first <= Point{line, 0}; ++next) {
        text += marks[next].second;
      }
      auto output = table->table->output();
      std::erase_if(output.table.commands,
                    [](const description::Command &command) { return !command.path; });
      for (const auto &piece : description::piecesOf(output, 0)) {
        text += piece;
      }
      lines.push_back(std::move(text));
      line = table->end() - 1;
      ++table;
      continue;
    }
    auto [cell, width] = rowOf(line);
    auto continues = wraps(line) && line + 1 < end;
    if (!continues) {
      width = writtenIn(line);
    }
    Cell last;
    for (uint32_t column = 0; column < width; ++column) {
      for (; next < marks.size() && marks[next].first <= Point{line, column}; ++next) {
        text += marks[next].second;
      }
      const auto &each = cell[column];
      if (each.tail || each.spare) {
        continue;
      }
      if (!alike(each, last)) {
        text += pen(each);
      }
      if (each.link != last.link) {
        text += "\33]8;;" + links_[each.link] + "\33\\";
      }
      last = each;
      desktop::text::append(text, each.character);
      for (auto mark : marks_[each.marks]) {
        desktop::text::append(text, mark);
      }
    }
    if (last.link) {
      text += "\33]8;;\33\\";
    }
    if (!alike(last, Cell{})) {
      text += "\33[0m";
    }
    for (; next < marks.size() && marks[next].first.line <= line; ++next) {
      text += marks[next].second;
    }
    if (!continues) {
      text += '\n';
    }
    lines.push_back(std::move(text));
  }
  for (; next < marks.size(); ++next) {
    lines.push_back(marks[next].second);
  }
  // A command that was running ends here, with no status.
  if (known && commands[known - 1].output && !commands[known - 1].end) {
    lines.push_back("\33]133;D\33\\");
  }

  size_t length = 0;
  auto from = lines.size();
  while (from && length + lines[from - 1].size() <= kLongestTranscript) {
    length += lines[--from].size();
  }
  std::string whole;
  whole.reserve(length);
  for (; from < lines.size(); ++from) {
    whole += lines[from];
  }
  return whole;
}
} // namespace desktop::terminal

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Terminal's text names, and choosing among it
 *   Desktop Core Program
 **********************************************************/
#include "screen.h"
#include <algorithm>
#include <cstdlib>
#include <map>
#include <text/utf8.h>
#include <utility>

namespace desktop::terminal {
namespace {
// The letters labels are made of, the easiest to reach first.
constexpr std::string_view kLetters = "asdfghjklqwertyuiopzxcvbnm";

// A path as it is without a shell, which takes `~` for the home directory.
std::string expanded(const std::string &path) {
  const char *home = path.starts_with("~/") ? std::getenv("HOME") : nullptr;
  return home ? home + path.substr(1) : path;
}

std::string within(const std::string &folder, const std::string &path) {
  return path.starts_with('/') || folder.empty()
             ? path
             : folder + (folder.ends_with('/') ? "" : "/") + path;
}

// The folder a build says it has gone to, between quotes, as make and ninja write it, empty for one
// it has come back from, and nothing for any other line.
std::optional<std::string> folderIn(std::u32string_view line) {
  constexpr std::u32string_view kEntering = U": Entering directory ",
                                kLeaving = U": Leaving directory ";
  if (line.contains(kLeaving)) {
    return std::string();
  }
  auto at = line.find(kEntering);
  if (at == std::u32string_view::npos) {
    return std::nullopt;
  }
  auto quoted = line.substr(at + kEntering.size());
  auto end = quoted.find_last_of(U"'\u2019");
  if (quoted.size() < 3 || end == std::u32string_view::npos || end < 2) {
    return std::nullopt;
  }
  return targets::narrow(quoted.substr(1, end - 1));
}
} // namespace

uint64_t Screen::readLine(uint64_t line, std::u32string &text, std::vector<Point> &places) const {
  text.clear();
  places.clear();
  for (;;) {
    auto width = lineWidth(line);
    auto wrapped = lineWrapped(line);
    // The blanks ending a row that does not wrap are not text anyone wrote.
    if (!wrapped) {
      while (width && lineCell(line, width - 1)->character == U' ' &&
             !lineCell(line, width - 1)->marks) {
        --width;
      }
    }
    for (uint32_t column = 0; column < width; ++column) {
      const auto *cell = lineCell(line, column);
      if (cell->tail || cell->spare) {
        continue;
      }
      text.push_back(cell->character);
      places.push_back({line, column});
      for (auto mark : marks_[cell->marks]) {
        text.push_back(mark);
        places.push_back({line, column});
      }
    }
    ++line;
    if (!wrapped || line >= endLine()) {
      return line;
    }
  }
}

std::vector<std::pair<uint64_t, std::string>> Screen::foldersOf(const Command &command) const {
  std::vector<std::pair<uint64_t, std::string>> folders;
  auto range = outputOf(command);
  if (!range) {
    return folders;
  }
  const auto &first = command.directory.empty() ? directory_ : command.directory;
  std::vector<std::string> entered{first};
  folders.emplace_back(range->first.line, first);
  std::u32string text;
  std::vector<Point> places;
  for (auto line = range->first.line; line <= range->second.line && line < endLine();) {
    auto from = line;
    line = readLine(line, text, places);
    auto folder = folderIn(text);
    if (!folder) {
      continue;
    }
    if (!folder->empty()) {
      entered.push_back(within(entered.back(), *folder));
    } else if (entered.size() > 1) {
      entered.pop_back();
    }
    folders.emplace_back(from, entered.back());
  }
  return folders;
}

std::vector<Screen::Found> Screen::foundIn(uint64_t first, uint64_t last, bool placed) const {
  while (first > oldestLine() && lineWrapped(first - 1)) {
    --first;
  }
  std::vector<Found> all;
  // The folders of the command the last file was of.
  uint64_t told = 0;
  std::vector<std::pair<uint64_t, std::string>> folders;
  auto folderAt = [&](uint64_t line) {
    const auto *command = commandAtOrBefore(line);
    if (!command || !command->output) {
      return directory_;
    }
    if (std::exchange(told, command->serial) != command->serial) {
      folders = foldersOf(*command);
    }
    auto after =
        std::ranges::upper_bound(folders, line, {}, &std::pair<uint64_t, std::string>::first);
    return after == folders.begin() ? directory_ : std::prev(after)->second;
  };

  std::u32string text;
  std::vector<Point> places;
  for (auto line = first; line <= last && line < endLine();) {
    // What is in a table has buttons of its own.
    if (const auto *block = blockAt(line)) {
      line = block->end();
      continue;
    }
    line = readLine(line, text, places);
    auto cells = [&](size_t from, size_t to) {
      return std::vector<Point>(places.begin() + static_cast<ptrdiff_t>(from),
                                places.begin() + static_cast<ptrdiff_t>(to));
    };
    std::vector<Found> here;
    // The text of a link stands for where it goes.
    for (size_t at = 0; at < places.size();) {
      auto linkOf = [&](size_t index) {
        return lineCell(places[index].line, places[index].column)->link;
      };
      auto link = linkOf(at);
      auto end = at + 1;
      while (end < places.size() && linkOf(end) == link) {
        ++end;
      }
      if (link && !placed) {
        here.push_back(
            {{.kind = Target::Kind::kUrl, .first = at, .last = end, .text = links_[link]},
             cells(at, end),
             {}});
      }
      if (link) {
        std::fill(text.begin() + static_cast<ptrdiff_t>(at),
                  text.begin() + static_cast<ptrdiff_t>(end), U' ');
      }
      at = end;
    }
    for (auto &target : targetsIn(text)) {
      if (placed && !target.line) {
        continue;
      }
      Found found{std::move(target), cells(target.first, target.last), {}};
      if (found.target.kind == Target::Kind::kPath) {
        found.folder = folderAt(found.cells.front().line);
      }
      here.push_back(std::move(found));
    }
    std::ranges::sort(here, {}, [](const Found &found) { return found.target.first; });
    std::ranges::move(here, std::back_inserter(all));
  }
  return all;
}

Screen::Named Screen::namedBy(const Found &found) {
  const auto &target = found.target;
  Named named{target.named(), target.text, {}, found.folder};
  if (target.kind == Target::Kind::kUrl) {
    named.opened = target.text;
  } else if (target.kind == Target::Kind::kPath) {
    auto placed = target;
    placed.text = expanded(target.text);
    named.opened = placed.named();
  }
  return named;
}

size_t Screen::startPicking() {
  stopPicking();
  over_.clear();
  followed_.clear();
  picking_ = true;
  hovered_ = 0;
  auto top = retired_ - viewOffset_;
  found_ = foundIn(top, top + rows_ - 1);
  // What can be seen of each, clear of the pinned command.
  if (pinnedCommand()) {
    ++top;
  }
  for (auto &found : found_) {
    std::erase_if(found.cells, [&](Point cell) {
      return cell.line < top || cell.line >= retired_ - viewOffset_ + rows_;
    });
  }
  std::erase_if(found_, [](const Found &found) { return found.cells.empty(); });

  // The same thing has the same label wherever it is, and what is nearest the prompt the easiest.
  std::map<std::pair<std::string, std::string>, size_t> known;
  std::vector<size_t> numbers(found_.size());
  for (auto index = found_.size(); index--;) {
    auto named = namedBy(found_[index]);
    numbers[index] =
        known.emplace(std::pair{named.copied, named.folder}, known.size()).first->second;
  }
  labels_.assign(found_.size(), {});
  for (size_t index = 0; index < found_.size(); ++index) {
    auto number = numbers[index];
    if (known.size() <= kLetters.size()) {
      labels_[index] = kLetters[number];
    } else if (number < kLetters.size() * kLetters.size()) {
      labels_[index] = {kLetters[number / kLetters.size()], kLetters[number % kLetters.size()]};
    }
  }
  showLabels();
  showNote(found_.empty() ? "Nothing to pick"
                          : "Type a label to open.  Shift copies.  Alt types at the prompt.");
  return known.size();
}

std::optional<Screen::Named> Screen::pick(char letter) {
  auto typed = labelTyped_ + letter;
  std::optional<Named> chosen;
  auto some = false;
  for (size_t index = 0; index < found_.size() && !chosen; ++index) {
    some = some || labels_[index].starts_with(typed);
    if (labels_[index] == typed) {
      chosen = namedBy(found_[index]);
    }
  }
  if (chosen) {
    stopPicking();
  } else if (some) {
    labelTyped_ = std::move(typed);
    showLabels();
  }
  return chosen;
}

void Screen::stopPicking() {
  if (!picking_) {
    return;
  }
  picking_ = false;
  found_.clear();
  labels_.clear();
  labelTyped_.clear();
  over_.clear();
  removeOverlay(linkTarget_);
  repaint();
}

void Screen::showLabels() {
  over_.clear();
  for (size_t index = 0; index < found_.size(); ++index) {
    const auto &label = labels_[index];
    if (label.empty() || !label.starts_with(labelTyped_)) {
      continue;
    }
    const auto &cells = found_[index].cells;
    for (auto cell : cells) {
      over_[cell].underlined = true;
    }
    // What is left to type, over the start of it.
    auto at = cells.front();
    for (auto letter : std::string_view(label).substr(labelTyped_.size())) {
      if (at.column < columns_) {
        over_[at].label = static_cast<unsigned char>(letter);
      }
      ++at.column;
    }
  }
  repaint();
}

std::optional<Screen::Named> Screen::openableAt(float x, float y) const {
  auto found = foundAt(x, y);
  return found ? std::optional(namedBy(*found)) : std::nullopt;
}

std::optional<Screen::Found> Screen::foundAt(float x, float y) const {
  if (x < 0 || y < 0 || x >= unitsOf(textWidth_) || overPinned(x, y) || badgeUnder(x, y)) {
    return std::nullopt;
  }
  auto point = pointAt(x, y, true);
  if (const auto *cell = lineCell(point.line, point.column); cell && cell->tail && point.column) {
    --point.column;
  }
  for (auto &found : foundIn(point.line, point.line)) {
    auto opens =
        found.target.kind == Target::Kind::kUrl || found.target.kind == Target::Kind::kPath;
    if (opens && std::ranges::contains(found.cells, point)) {
      return std::move(found);
    }
  }
  return std::nullopt;
}

void Screen::setFollowing(bool held) {
  if (following_ != held) {
    following_ = held;
    follow();
  }
}

void Screen::follow() {
  if (picking_) {
    return;
  }
  // A program that has the mouse is told of the click instead, and a link shows it is one itself.
  constexpr auto kMouse =
      bitOf(Mode::kMousePresses) | bitOf(Mode::kMouseDrags) | bitOf(Mode::kMouseMotion);
  std::vector<Point> cells;
  if (following_ && !hovered_ && !dragging_ && !(modes_ & kMouse)) {
    if (auto found = foundAt(pointerX_, pointerY_)) {
      cells = std::move(found->cells);
    }
  }
  if (cells == followed_) {
    return;
  }
  followed_ = std::move(cells);
  over_.clear();
  for (auto cell : followed_) {
    over_[cell].underlined = true;
  }
  repaint();
}

std::optional<Screen::Named> Screen::nextReference() {
  const auto *command = commandToSelect();
  auto range = command ? outputOf(*command) : std::nullopt;
  if (!range) {
    return std::nullopt;
  }
  auto [start, end] = *range;
  std::vector<std::pair<std::string, Found>> places;
  for (auto &found : foundIn(start.line, end.line, true)) {
    if (found.cells.front() < start || found.cells.front() >= end) {
      continue;
    }
    // Each place once, however many times it is named.
    auto key =
        within(found.folder, expanded(found.target.text)) + ":" + std::to_string(found.target.line);
    if (!std::ranges::contains(places, key, &std::pair<std::string, Found>::first)) {
      places.emplace_back(std::move(key), std::move(found));
    }
  }
  if (places.empty()) {
    return std::nullopt;
  }
  size_t next = 0;
  if (reference_.first == command->serial) {
    auto last = std::ranges::find(places, reference_.second, &std::pair<std::string, Found>::first);
    next =
        last == places.end() ? 0 : (static_cast<size_t>(last - places.begin()) + 1) % places.size();
  }
  reference_ = {command->serial, places[next].first};
  const auto &found = places[next].second;
  auto last = found.cells.back();
  const auto *cell = lineCell(last.line, last.column);
  selectText(found.cells.front(), {last.line, last.column + (cell && cell->wide ? 2 : 1)});
  showAround(found.cells.front().line);
  return namedBy(found);
}
} // namespace desktop::terminal

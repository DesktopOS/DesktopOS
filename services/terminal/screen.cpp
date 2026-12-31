// wcwidth() is an X/Open function, declared only when asked for; _DEFAULT_SOURCE keeps the rest.
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "screen.h"
#include "include/core/SkPathBuilder.h"
#include <algorithm>
#include <base/clock.h>
#include <base/log.h>
#include <cmath>
#include <cstring>
#include <iterator>
#include <text/casefold.h>
#include <text/utf8.h>
#include <tuple>
#include <ui/fonts.h>
#include <ui/paint.h>
#include <wchar.h>

namespace desktop::terminal {
uint64_t monotonicMicroseconds() {
  uint64_t nanoseconds = 0;
  if (base::clockGet(Clock::kMonotonic, &nanoseconds) != SystemCallError::kSuccess) {
    return 0;
  }
  return nanoseconds / 1000;
}

const Screen::Cell &Screen::viewCellAt(uint32_t column, uint32_t row) const {
  auto index = history_.size() - viewOffset_ + row;
  if (index < history_.size()) {
    const auto &saved = history_[index].cells;
    static const Cell blank;
    return column < saved.size() ? saved[column] : blank;
  }
  return cells_[(index - history_.size()) * columns_ + column];
}

const Screen::Cell *Screen::lineCell(uint64_t line, uint32_t column) const {
  if (line < oldestLine() || line >= endLine() || column >= lineWidth(line)) {
    return nullptr;
  }
  if (line < retired_) {
    return &history_[line - oldestLine()].cells[column];
  }
  return &cells_[(line - retired_) * columns_ + column];
}

uint32_t Screen::lineWidth(uint64_t line) const {
  if (line < oldestLine() || line >= endLine()) {
    return 0;
  }
  return line < retired_ ? static_cast<uint32_t>(history_[line - oldestLine()].cells.size())
                         : columns_;
}

bool Screen::lineWrapped(uint64_t line) const {
  if (line < oldestLine() || line >= endLine()) {
    return false;
  }
  return line < retired_ ? history_[line - oldestLine()].wrapped : wrapped_[line - retired_];
}

void Screen::remember(uint32_t row) {
  auto first = cells_.begin() + static_cast<size_t>(row) * columns_;
  history_.push_back({{first, first + columns_}, wrapped_[row]});
  ++retired_;
  if (history_.size() > scrollback_) {
    history_.pop_front();
    checkSelection();
    expireCommands();
    expireTables();
  }
  if (viewOffset_) {
    viewOffset_ = std::min(viewOffset_ + 1, scrollbackRows());
  }
  damageBar();
}

namespace {
// What a double click selects a run of: blanks, word characters, or other marks. Word characters
// include those of paths and addresses, so a double click takes a whole file name or URL.
int classOf(char32_t character) {
  if (character == U' ') {
    return 0;
  }
  if (character >= 0x80 || (character >= U'0' && character <= U'9') ||
      (character >= U'a' && character <= U'z') || (character >= U'A' && character <= U'Z') ||
      std::u32string_view(U"_-./~+@%#:=?&").find(character) != std::u32string_view::npos) {
    return 1;
  }
  return 2;
}
} // namespace

Screen::Point Screen::pointAt(float x, float y, bool cell) const {
  auto scale = static_cast<float>(window_->configuration().scale) / window::kUnitScale;
  auto across = x * scale / cellWidth();
  auto down = y * scale / cellHeight();
  auto top = retired_ - viewOffset_;
  // Above the view is the start of its first row, and below it the end of its last.
  if (down < 0) {
    return {top, 0};
  }
  if (down >= rows_) {
    return {top + rows_ - 1, cell ? columns_ - 1 : columns_};
  }
  auto line = top + static_cast<uint64_t>(down);
  if (cell) {
    return {line, static_cast<uint32_t>(std::clamp(across, 0.0f, columns_ - 1.0f))};
  }
  return {line, static_cast<uint32_t>(std::clamp(std::round(across), 0.0f, float(columns_)))};
}

std::pair<Screen::Point, Screen::Point> Screen::unitAt(Point point, Unit unit) const {
  if (unit == Unit::kCharacter) {
    return {point, point};
  }
  if (unit == Unit::kLine) {
    auto first = point.line;
    while (first > oldestLine() && lineWrapped(first - 1)) {
      --first;
    }
    auto last = point.line;
    while (last + 1 < endLine() && lineWrapped(last)) {
      ++last;
    }
    return {{first, 0}, {last, lineWidth(last)}};
  }

  // A wide character's tail is of its character's class; a cell past a narrower saved row is
  // blank.
  auto classAt = [&](uint32_t column) {
    if (column && lineCell(point.line, column) && lineCell(point.line, column)->tail) {
      --column;
    }
    const auto *cell = lineCell(point.line, column);
    return cell ? classOf(cell->character) : 0;
  };
  auto width = std::max(lineWidth(point.line), point.column + 1);
  auto kind = classAt(point.column);
  auto first = point.column;
  while (first && classAt(first - 1) == kind) {
    --first;
  }
  auto last = point.column + 1;
  while (last < width && classAt(last) == kind) {
    ++last;
  }
  return {{point.line, first}, {point.line, last}};
}

void Screen::select(Point head) {
  auto [headStart, headEnd] = unitAt(head, unit_);
  auto start = std::min(anchorStart_, headStart);
  auto end = std::max(anchorEnd_, headEnd);
  // Neither end splits a wide character.
  if (const auto *cell = lineCell(start.line, start.column); cell && cell->tail && start.column) {
    --start.column;
  }
  if (const auto *cell = lineCell(end.line, end.column); cell && cell->tail) {
    ++end.column;
  }
  if (start == start_ && end == end_) {
    return;
  }
  start_ = start;
  end_ = end;
  selectionText_ = textOf(start_, end_);
  selectionTouched_ = false;
  repaint();
}

void Screen::selectToPointer() {
  if (anchorStart_.line < oldestLine()) {
    clearSelection();
    return;
  }
  select(pointAt(pointerX_, pointerY_, unit_ != Unit::kCharacter));
}

void Screen::clearSelection() {
  dragging_ = false;
  selectedByFind_ = false;
  if (!selecting()) {
    return;
  }
  start_ = end_ = {};
  selectionText_.clear();
  selectionTouched_ = false;
  repaint();
}

std::string Screen::textOf(Point start, Point end) const {
  std::string text;
  for (auto line = start.line; line <= end.line && line < endLine(); ++line) {
    // A table is taken whole, as the text its command gave with it.
    if (const auto *block = blockAt(line); block && Point{line, 0} < end) {
      text += block->table->output().text;
      while (text.ends_with('\n')) {
        text.pop_back();
      }
      line = block->end() - 1;
      if (line < end.line) {
        text += '\n';
      }
      continue;
    }
    auto width = lineWidth(line);
    auto from = line == start.line ? start.column : 0;
    auto to = line == end.line ? std::min(end.column, width) : width;
    std::string segment;
    for (auto column = from; column < to; ++column) {
      const auto *cell = lineCell(line, column);
      if (cell->tail || cell->spare) {
        continue;
      }
      desktop::text::append(segment, cell->character);
      for (auto mark : marks_[cell->marks]) {
        desktop::text::append(segment, mark);
      }
    }
    // A row that ends where its text does, rather than wrapping, has blanks after it rather than
    // spaces anyone typed.
    auto wrapped = lineWrapped(line);
    if (!wrapped && (line != end.line || end.column >= width)) {
      segment.erase(segment.find_last_not_of(' ') + 1);
    }
    text += segment;
    if (line != end.line && !wrapped) {
      text += '\n';
    }
  }
  return text;
}

std::pair<uint32_t, uint32_t> Screen::selectedColumns(uint32_t row) const {
  auto line = retired_ - viewOffset_ + row;
  if (!selecting() || line < start_.line || line > end_.line) {
    return {0, 0};
  }
  auto from = line == start_.line ? start_.column : 0;
  // To the edge from a selection reaching the end of a row, even one saved narrower than the view.
  auto to = (line != end_.line || end_.column >= lineWidth(line)) ? columns_ : end_.column;
  return {from, to};
}

void Screen::checkSelection() {
  if (!selecting()) {
    return;
  }
  if (start_.line < oldestLine()) {
    clearSelection();
    return;
  }
  if (selectionTouched_) {
    selectionTouched_ = false;
    if (textOf(start_, end_) != selectionText_) {
      clearSelection();
    }
  }
}

std::string Screen::selection() {
  checkSelection();
  return selectionText_;
}

const Screen::Command *Screen::commandAtOrBefore(uint64_t line) const {
  auto after = std::ranges::upper_bound(commands_, line, {},
                                        [](const Command &command) { return command.prompt.line; });
  return after == commands_.begin() ? nullptr : &*std::prev(after);
}

const Screen::Command *Screen::commandNamed(uint64_t serial) const {
  auto found = std::ranges::find(commands_, serial, &Command::serial);
  return found == commands_.end() ? nullptr : &*found;
}

uint64_t Screen::lastTyped(const Command &command) {
  return command.output->line > command.input.line ? command.output->line - 1 : command.input.line;
}

std::string Screen::typedFor(const Command &command) const {
  if (!command.output || *command.output <= command.input) {
    return {};
  }
  auto typed = textOf(command.input, *command.output);
  typed.erase(typed.find_last_not_of('\n') + 1);
  return typed;
}

std::string Screen::typedFor(uint64_t command) const {
  const auto *found = commandNamed(command);
  return found ? typedFor(*found) : std::string();
}

std::optional<std::pair<Screen::Point, Screen::Point>>
Screen::outputOf(const Command &command) const {
  if (!command.output) {
    return std::nullopt;
  }
  auto start = std::max(*command.output, Point{oldestLine(), 0});
  // Where a command still running has got to.
  auto end = command.end ? *command.end : Point{retired_ + y_, x_};
  if (end <= start) {
    return std::nullopt;
  }
  // The newline that ended the output is not part of it.
  if (end.column == 0 && end.line > start.line) {
    end = {end.line - 1, lineWidth(end.line - 1)};
  }
  return std::pair{start, end};
}

std::string Screen::outputOf(uint64_t command) const {
  const auto *found = commandNamed(command);
  auto range = found ? outputOf(*found) : std::nullopt;
  return range ? textOf(range->first, range->second) : std::string();
}

Screen::Badge Screen::badgeOf(const Command &command) {
  Badge badge;
  badge.command = command.serial;
  auto add = [&badge](std::string_view text) {
    for (size_t offset = 0; offset < text.size();) {
      badge.text.push_back(desktop::text::next(text, offset));
    }
  };
  if (auto took = durationText(command.milliseconds); !took.empty()) {
    add(took + " ");
  }
  badge.quiet = badge.text.size();
  if (*command.status == 0) {
    add("\u2713");
    badge.ink = kPaletteInk | 8;
  } else {
    add("\u2717 " + std::to_string(*command.status));
    badge.ink = kPaletteInk | 9;
  }
  return badge;
}

std::optional<Screen::Badge> Screen::badgeFor(uint32_t row) const {
  auto line = retired_ - viewOffset_ + row;
  const auto *command = commandAtOrBefore(line);
  if (!command || !command->end || !command->status || lastTyped(*command) != line) {
    return std::nullopt;
  }
  auto badge = badgeOf(*command);
  badge.pointed = command->serial == pointedMark_;

  // At the right edge with a column clear before it, or not at all, so it never touches the row's
  // own text. The time goes first where there is no room for both.
  uint32_t blank = 0;
  for (; blank < columns_; ++blank) {
    const auto &cell = viewCellAt(columns_ - 1 - blank, row);
    if (cell.character != U' ' || cell.marks) {
      break;
    }
  }
  if (blank < badge.text.size() + 2) {
    badge.text.erase(0, std::exchange(badge.quiet, 0));
  }
  if (blank < badge.text.size() + 2) {
    return std::nullopt;
  }
  badge.first = columns_ - static_cast<uint32_t>(badge.text.size()) - 1;
  return badge;
}

std::optional<Screen::Badge> Screen::badgeUnder(float x, float y) const {
  auto point = pointAt(x, y, true);
  auto top = retired_ - viewOffset_;
  if (blockAt(point.line)) {
    return std::nullopt;
  }
  auto badge = badgeFor(static_cast<uint32_t>(point.line - top));
  // With the clear column before it, as a check mark alone is a small thing to point at. The one
  // after it is left for a selection from the end of the row.
  return badge && point.column + 1 >= badge->first &&
                 point.column < badge->first + badge->text.size()
             ? badge
             : std::nullopt;
}

const Screen::Command *Screen::pinnedCommand() const {
  if (!viewOffset_) {
    return nullptr;
  }
  auto top = retired_ - viewOffset_;
  const auto *command = commandAtOrBefore(top);
  if (!command || !command->output || lastTyped(*command) >= top ||
      (command->end && *command->end <= Point{top, 0})) {
    return nullptr;
  }
  return command;
}

bool Screen::overPinned(float x, float y) const {
  if (!pinnedRow_.width) {
    return false;
  }
  return x >= 0 && x < unitsOf(pinnedRow_.width) && y >= 0 && y < unitsOf(pinnedRow_.height);
}

void Screen::moveCursorTo(Point target) {
  cursorMove_ = 0;
  if (!prompted_ || primary_ || viewOffset_ || commands_.empty()) {
    return;
  }
  const auto &input = commands_.back().input;
  Point cursor{retired_ + y_, pending_ ? columns_ : x_};
  if (cursor < input || target.line < input.line) {
    return;
  }
  // Below the cursor's row, only what wrapped from it is known to be the same text, and not a list
  // the shell shows under it.
  for (auto line = cursor.line; line < target.line; ++line) {
    if (!lineWrapped(line)) {
      return;
    }
  }
  target = std::max(target, input);
  // To the end of a row's text at most, which is at least where the cursor is.
  if (!lineWrapped(target.line)) {
    auto end = lineWidth(target.line);
    while (end && lineCell(target.line, end - 1)->character == U' ' &&
           !lineCell(target.line, end - 1)->tail) {
      --end;
    }
    if (target.line == cursor.line) {
      end = std::max(end, cursor.column);
    }
    target.column = std::min(target.column, end);
    target = std::max(target, input);
  }
  // A key press for each character between them, and for each line break in what was typed.
  auto [from, to] = std::minmax(cursor, target);
  int64_t count = 0;
  for (auto line = from.line; line <= to.line; ++line) {
    auto first = line == from.line ? from.column : 0;
    auto last = line == to.line ? to.column : lineWidth(line);
    auto wrapped = lineWrapped(line);
    if (line != to.line && !wrapped) {
      while (last > first && lineCell(line, last - 1)->character == U' ' &&
             !lineCell(line, last - 1)->tail) {
        --last;
      }
      ++count;
    }
    for (auto column = first; column < last; ++column) {
      const auto *cell = lineCell(line, column);
      count += cell && !cell->tail && !cell->spare ? 1 : 0;
    }
  }
  cursorMove_ = target < cursor ? -count : count;
}

Screen::Cell Screen::shownCell(uint32_t column, uint32_t row,
                               const std::optional<Badge> &badge) const {
  auto cell = viewCellAt(column, row);
  if (badge && column >= badge->first && column - badge->first < badge->text.size()) {
    auto index = column - badge->first;
    cell.character = badge->text[index];
    cell.foreground = index < badge->quiet ? kPaletteInk | 8 : badge->ink;
    cell.underline = badge->pointed ? Underline::kSingle : Underline::kNone;
  }
  if (!over_.empty()) {
    auto over = over_.find({retired_ - viewOffset_ + row, column});
    if (over != over_.end() && over->second.label) {
      // A letter of a label, in black or white on the scheme's yellow.
      auto yellow = scheme_.palette[11];
      cell = {.character = over->second.label,
              .foreground = luminance(yellow) < 128 ? 0xffffffu : 0x000000u,
              .background = yellow,
              .bold = true};
    } else if (over != over_.end() && over->second.underlined) {
      cell.underline = Underline::kSingle;
    }
  }
  return cell;
}

void Screen::setLink(std::string_view uri) {
  if (uri.empty()) {
    link_ = 0;
    return;
  }
  if (auto found = linkIndices_.find(std::string(uri)); found != linkIndices_.end()) {
    link_ = found->second;
    return;
  }
  if (linkBytes_ + uri.size() > kMaximumLinkBytes ||
      (freeLinks_.empty() && links_.size() >= kMaximumLinks)) {
    collectLinks();
  }
  if (linkBytes_ + uri.size() > kMaximumLinkBytes ||
      (freeLinks_.empty() && links_.size() >= kMaximumLinks)) {
    link_ = 0;
    return;
  }
  uint16_t index;
  if (!freeLinks_.empty()) {
    index = freeLinks_.back();
    freeLinks_.pop_back();
    links_[index] = uri;
  } else {
    index = static_cast<uint16_t>(links_.size());
    links_.emplace_back(uri);
  }
  linkBytes_ += uri.size();
  linkIndices_.emplace(uri, index);
  link_ = index;
}

void Screen::collectLinks() {
  std::vector<bool> used(links_.size(), false);
  auto use = [&used](const std::vector<Cell> &cells, const std::deque<Line> &history) {
    for (const auto &cell : cells) {
      used[cell.link] = true;
    }
    for (const auto &line : history) {
      for (const auto &cell : line.cells) {
        used[cell.link] = true;
      }
    }
  };
  use(cells_, history_);
  if (primary_) {
    use(primary_->cells, primary_->history);
  }
  used[0] = used[link_] = true;
  for (size_t index = 1; index < links_.size(); ++index) {
    if (used[index] || links_[index].empty()) {
      continue;
    }
    linkIndices_.erase(links_[index]);
    linkBytes_ -= links_[index].size();
    links_[index].clear();
    freeLinks_.push_back(static_cast<uint16_t>(index));
  }
}

uint16_t Screen::linkUnder(float x, float y) const {
  if (overPinned(x, y)) {
    return 0;
  }
  auto point = pointAt(x, y, true);
  const auto *cell = lineCell(point.line, point.column);
  return cell ? cell->link : 0;
}

std::string Screen::linkAt(float x, float y) const { return links_[linkUnder(x, y)]; }

std::string Screen::linkToOpen() {
  checkSelection();
  if (!selecting()) {
    return links_[hovered_];
  }
  uint16_t link = 0;
  for (auto line = start_.line; line <= end_.line; ++line) {
    auto last = line == end_.line ? end_.column : lineWidth(line);
    for (auto column = line == start_.line ? start_.column : 0; column < last; ++column) {
      const auto *cell = lineCell(line, column);
      // Blanks a selection reaches past its text are left out, as textOf leaves them out.
      if (!cell || (!cell->link && cell->character == U' ')) {
        continue;
      }
      if (!cell->link || (link && cell->link != link)) {
        return {};
      }
      link = cell->link;
    }
  }
  return links_[link];
}

void Screen::find(std::string_view text) {
  if (selectedByFind_) {
    clearSelection();
  }
  matches_.clear();
  currentMatch_.reset();
  findFrom_ = kNoLine;
  needle_.clear();
  auto capitals = false;
  for (size_t offset = 0; offset < text.size();) {
    auto character = desktop::text::next(text, offset);
    capitals = capitals || desktop::text::fold(character) != character;
    needle_.push_back(character);
  }
  ignoreCase_ = !capitals;
  if (ignoreCase_) {
    for (auto &character : needle_) {
      character = desktop::text::fold(character);
    }
  }
  if (needle_.empty()) {
    repaint();
    return;
  }
  searchFrom(oldestLine());
  repaint();

  // What is nearest the bottom of the view, or failing that the newest.
  Point bottom{retired_ - viewOffset_ + rows_, 0};
  auto after = std::ranges::upper_bound(matches_, bottom, {},
                                        [](const Match &match) { return match.start; });
  if (after != matches_.begin()) {
    selectMatch(*std::prev(after));
  } else if (!matches_.empty()) {
    selectMatch(matches_.back());
  }
}

void Screen::endFind() {
  selectedByFind_ = false;
  find({});
}

void Screen::searchFrom(uint64_t from) {
  // A match can begin on a row that wrapped from the one before.
  while (from > oldestLine() && lineWrapped(from - 1)) {
    --from;
  }
  std::u32string text;
  std::vector<Point> places;
  for (auto line = from; line < endLine();) {
    // A match in a table is all of the line the row is on.
    if (const auto *block = blockAt(line)) {
      for (size_t row = 0; row < block->table->rowCount(); ++row) {
        auto on = lineOf(*block, row);
        if (on < line || on >= block->end()) {
          continue;
        }
        text.clear();
        auto written = block->table->textOf(row);
        for (size_t offset = 0; offset < written.size();) {
          auto character = desktop::text::next(written, offset);
          text.push_back(ignoreCase_ ? desktop::text::fold(character) : character);
        }
        if (text.find(needle_) != std::u32string::npos) {
          matches_.push_back({{on, 0}, {on, columns_}});
        }
      }
      line = block->end();
      continue;
    }
    line = readLine(line, text, places);
    if (ignoreCase_) {
      std::ranges::transform(text, text.begin(), [](char32_t c) { return desktop::text::fold(c); });
    }
    for (auto position = text.find(needle_); position != std::u32string::npos;
         position = text.find(needle_, position + needle_.size())) {
      auto first = places[position], last = places[position + needle_.size() - 1];
      const auto *cell = lineCell(last.line, last.column);
      matches_.push_back({first, {last.line, last.column + (cell && cell->wide ? 2 : 1)}});
    }
  }
}

void Screen::updateFind() {
  if (needle_.empty()) {
    return;
  }
  // Output scrolled the oldest rows away.
  auto expired = std::ranges::lower_bound(matches_, Point{oldestLine(), 0}, {},
                                          [](const Match &match) { return match.start; });
  matches_.erase(matches_.begin(), expired);
  if (currentMatch_ && currentMatch_->line < oldestLine()) {
    currentMatch_.reset();
  }

  // Only the logical lines output touched are searched again, so a long scrollback costs nothing
  // while output streams.
  if (findFrom_ == kNoLine) {
    return;
  }
  auto first = findFrom_;
  findFrom_ = kNoLine;
  while (first > oldestLine() && lineWrapped(first - 1)) {
    --first;
  }
  auto kept = std::ranges::lower_bound(matches_, Point{first, 0}, {},
                                       [](const Match &match) { return match.start; });
  matches_.erase(kept, matches_.end());
  searchFrom(first);
  repaint();
}

std::string Screen::findStatus() {
  if (needle_.empty()) {
    return {};
  }
  updateFind();
  if (matches_.empty()) {
    return "No matches";
  }
  auto total = std::to_string(matches_.size());
  if (!currentMatch_) {
    return total + " matches";
  }
  auto at = std::ranges::lower_bound(matches_, *currentMatch_, {},
                                     [](const Match &match) { return match.start; });
  if (at == matches_.end() || at->start != *currentMatch_) {
    return total + " matches";
  }
  return std::to_string(matches_.end() - at) + " of " + total;
}

bool Screen::findNext(bool older) {
  updateFind();
  if (matches_.empty()) {
    return false;
  }
  size_t index;
  if (!currentMatch_) {
    index = matches_.size() - 1;
  } else {
    auto at = std::ranges::lower_bound(matches_, *currentMatch_, {},
                                       [](const Match &match) { return match.start; }) -
              matches_.begin();
    auto count = static_cast<ptrdiff_t>(matches_.size());
    index =
        static_cast<size_t>(older ? (at > 0 ? at - 1 : count - 1) : (at + 1 < count ? at + 1 : 0));
  }
  selectMatch(matches_[index]);
  return true;
}

void Screen::selectText(Point start, Point end) {
  unit_ = Unit::kCharacter;
  anchorStart_ = start;
  anchorEnd_ = end;
  anchored_ = true;
  select(end);
}

void Screen::selectMatch(const Match &match) {
  currentMatch_ = match.start;
  if (auto *block = blockAt(match.start.line)) {
    // The table's row is chosen in place of selecting text.
    clearSelection();
    if (auto row = rowOn(*block, match.start.line)) {
      block->table->choose(*row);
      repaint();
    }
  } else {
    selectText(match.start, match.end);
    selectedByFind_ = true;
  }
  showAround(match.start.line);
}

void Screen::showAround(uint64_t line) {
  // The rows the panel and a pinned command cover do not count as in view.
  auto top = retired_ - viewOffset_;
  auto covered = panel_.width      ? (panel_.y + panel_.height + cellHeight() - 1) / cellHeight()
                 : pinnedCommand() ? 1
                                   : 0;
  if (line >= top + covered && line < top + rows_) {
    return;
  }
  auto wanted = line > rows_ / 2 ? line - rows_ / 2 : 0;
  scrollView(static_cast<int64_t>(retired_) - static_cast<int64_t>(wanted) -
             static_cast<int64_t>(viewOffset_));
}

void Screen::matchRow(uint32_t row) {
  matchedColumns_.assign(columns_, false);
  if (matches_.empty()) {
    return;
  }
  auto line = retired_ - viewOffset_ + row;
  auto first = std::ranges::lower_bound(matches_, Point{line, 0}, {},
                                        [](const Match &match) { return match.end; });
  for (auto match = first; match != matches_.end() && match->start.line <= line; ++match) {
    auto from = match->start.line == line ? match->start.column : 0;
    auto to = match->end.line == line ? std::min(match->end.column, columns_) : columns_;
    for (auto column = from; column < to; ++column) {
      matchedColumns_[column] = true;
    }
  }
}

SkCanvas *Screen::showPanel(float width, float height) {
  auto scale = static_cast<float>(window_->configuration().scale) / window::kUnitScale;
  auto pixelWidth = static_cast<uint32_t>(std::ceil(width * scale));
  auto pixelHeight = static_cast<uint32_t>(std::ceil(height * scale));
  // Against the right of the text, clear of the scrollbar.
  if (pixelWidth > textWidth_) {
    pixelWidth = textWidth_;
  }
  auto *canvas = placeOverlay(panel_, textWidth_ - pixelWidth, 0, pixelWidth, pixelHeight);
  return canvas;
}

void Screen::hidePanel() {
  panelCaret_ = {};
  removeOverlay(panel_);
}

bool Screen::overPanel(float x, float y) const {
  if (!panel_.width) {
    return false;
  }
  auto scale = static_cast<float>(window_->configuration().scale) / window::kUnitScale;
  auto left = panel_.x / scale;
  return x >= left && x < left + panel_.width / scale && y >= 0 && y < panel_.height / scale;
}

float Screen::panelX() const {
  auto scale = static_cast<float>(window_->configuration().scale) / window::kUnitScale;
  return panel_.x / scale;
}

float Screen::panelY() const { return 0; }

bool Screen::jumpedRow(uint32_t row) const {
  return jumped_ && *jumped_ == retired_ - viewOffset_ + row;
}

void Screen::commandMark(CommandMark kind, std::optional<int> status,
                         std::optional<uint64_t> milliseconds) {
  Point here{retired_ + y_, x_};
  auto *last = commands_.empty() ? nullptr : &commands_.back();
  prompted_ = kind == CommandMark::kInput;
  for (auto &block : blocks_) {
    if (block.table->ready(prompted_)) {
      markTable(block);
    }
  }
  running_.clear();
  if (kind == CommandMark::kPrompt) {
    reports_.prompt();
  } else if (kind == CommandMark::kOutput) {
    if (last && !last->output && last->input <= here) {
      running_ = textOf(last->input, here);
      running_.erase(running_.find_last_not_of('\n') + 1);
    }
    reports_.began(commandName(running_), monotonicMicroseconds());
  } else if (kind == CommandMark::kFinished) {
    reports_.finished(status, monotonicMicroseconds());
  }
  switch (kind) {
  case CommandMark::kPrompt:
    // The shell's prompt ends a link a program left open.
    link_ = 0;
    // It begins a line, though zsh fills the row above to its edge to get to a new one.
    if (!x_ && y_ && wrapped_[y_ - 1]) {
      wrapped_[y_ - 1] = false;
      dirty(y_ - 1);
    } else if (!x_ && !y_ && !history_.empty()) {
      history_.back().wrapped = false;
    }
    // A prompt redrawn, or one left behind by a command never run, is not a command. Neither is
    // what the cursor moved back over, which the new prompt is writing on.
    while (!commands_.empty() && (!commands_.back().output || commands_.back().prompt >= here)) {
      if (jumped_ && *jumped_ == commands_.back().prompt.line) {
        jumped_.reset();
        repaint();
      }
      commands_.pop_back();
    }
    cutCommands(here, {endLine(), 0});
    commands_.push_back({.prompt = here, .input = here, .serial = nextCommand_++});
    // Output that never ends a line, repeated at one place, cannot make more than the screen holds.
    if (commands_.size() > scrollback_ + rows_) {
      commands_.pop_front();
    }
    return;
  case CommandMark::kInput:
    if (last && !last->output) {
      last->input = here;
    }
    return;
  case CommandMark::kOutput:
    if (last && !last->output) {
      last->output = here;
      last->began = monotonicMicroseconds();
      last->directory = directory_;
    }
    return;
  case CommandMark::kFinished: {
    if (!last || !last->output || last->end) {
      return;
    }
    last->end = here;
    last->status = status;
    last->milliseconds = milliseconds.value_or((monotonicMicroseconds() - last->began) / 1000);
    if (status && commandFailed(*status)) {
      damageBar();
    }
    // What a command that was cut off, such as a dropped ssh, asked for and never gave back would
    // have the shell typed at by the pointer.
    constexpr auto kCommands = bitOf(Mode::kMousePresses) | bitOf(Mode::kMouseDrags) |
                               bitOf(Mode::kMouseMotion) | bitOf(Mode::kFocusEvents) |
                               bitOf(Mode::kSynchronized);
    modes_ &= ~kCommands;
    keyboard_.clear();
    // The row its status is shown on; badgeFor decides from the marks, which just changed.
    auto typed = lastTyped(*last);
    auto top = retired_ - viewOffset_;
    if (typed >= top && typed < top + rows_) {
      mark(static_cast<uint32_t>(typed - top));
    }
    return;
  }
  }
}

void Screen::dropCommands(Point from, Point to) {
  auto dropped = std::erase_if(commands_, [&](const Command &command) {
    return command.prompt >= from && command.prompt <= to;
  });
  if (dropped) {
    damageBar();
  }
  cutCommands(from, to);
  if (dropped && jumped_ &&
      !(commandAtOrBefore(*jumped_) && commandAtOrBefore(*jumped_)->prompt.line == *jumped_)) {
    clearJump();
  }
}

void Screen::cutCommands(Point from, Point to) {
  for (auto command = commands_.rbegin(); command != commands_.rend(); ++command) {
    auto above = command->end && *command->end <= from;
    for (auto *mark : {&command->output, &command->end}) {
      if (*mark && **mark > from && **mark <= to) {
        *mark = from;
      }
    }
    if (above) {
      return;
    }
  }
}

void Screen::expireCommands() {
  while (!commands_.empty() && commands_.front().prompt.line < oldestLine()) {
    commands_.pop_front();
  }
  if (jumped_ && *jumped_ < oldestLine()) {
    clearJump();
  }
}

void Screen::clearJump() {
  if (jumped_) {
    jumped_.reset();
    repaint();
  }
}

void Screen::reveal(uint64_t line) {
  auto top = retired_ - viewOffset_;
  if (line < top || line >= top + rows_) {
    scrollView(static_cast<int64_t>(retired_) - static_cast<int64_t>(line) -
               static_cast<int64_t>(viewOffset_));
  }
  if (line == retired_ - viewOffset_ && pinnedCommand()) {
    scrollView(1);
  }
}

bool Screen::jumpPrompt(bool older) {
  // The prompt to start from: the one last moved to; or the prompt being typed at, which is not a
  // command yet, or the end of what is shown when the view is scrolled back.
  uint64_t from;
  auto typing = !commands_.empty() && !commands_.back().output;
  if (jumped_) {
    from = *jumped_;
  } else if (viewOffset_) {
    from = older ? retired_ - viewOffset_ : retired_ - viewOffset_ + rows_ - 1;
  } else if (older) {
    from = typing ? commands_.back().prompt.line : endLine();
  } else {
    return false;
  }

  const Command *found = nullptr;
  if (older) {
    auto before = std::ranges::lower_bound(
        commands_, from, {}, [](const Command &command) { return command.prompt.line; });
    found = before == commands_.begin() ? nullptr : &*std::prev(before);
  } else {
    auto after = std::ranges::upper_bound(
        commands_, from, {}, [](const Command &command) { return command.prompt.line; });
    found = after == commands_.end() || !after->output ? nullptr : &*after;
  }

  // Past the newest command there is only the live screen, where it started.
  if (!found) {
    if (older) {
      return false;
    }
    clearJump();
    scrollView(-static_cast<int64_t>(viewOffset_));
    return true;
  }
  jumped_ = found->prompt.line;
  reveal(*jumped_);
  repaint();
  return true;
}

const Screen::Command *Screen::commandToSelect() const {
  if (jumped_) {
    return commandAtOrBefore(*jumped_);
  }
  for (auto candidate = commands_.rbegin(); candidate != commands_.rend(); ++candidate) {
    if (candidate->output && (!candidate->end || *candidate->output < *candidate->end)) {
      return &*candidate;
    }
  }
  return nullptr;
}

bool Screen::selectOutput() {
  const auto *command = commandToSelect();
  auto range = command ? outputOf(*command) : std::nullopt;
  if (!range) {
    return false;
  }
  selectText(range->first, range->second);
  reveal(range->first.line);
  return true;
}

void Screen::repaint() {
  staleRows_.assign(rows_, true);
  scrolled_ = 0;
  damageBar();
}

void Screen::scrollView(int64_t rows) {
  // Clamp before adding, so even a large input delta cannot overflow.
  auto distance = std::clamp(rows, -static_cast<int64_t>(viewOffset_),
                             static_cast<int64_t>(scrollbackRows() - viewOffset_));
  if (!distance) {
    return;
  }
  lift();
  viewOffset_ = static_cast<uint32_t>(static_cast<int64_t>(viewOffset_) + distance);
  repaint();
}

int64_t Screen::wheelRows(int32_t vertical) {
  // Window scroll events use 120ths of a detent. Preserve partial rows from smooth scrolling,
  // with wheelRows_ text rows per detent and positive input moving towards older output.
  auto accumulated = wheelRemainder_ + static_cast<int64_t>(vertical) * wheelRows_;
  wheelRemainder_ = accumulated % 120;
  return accumulated / 120;
}

void Screen::wheel(int32_t vertical) {
  scrollView(wheelRows(vertical));
  // The text scrolled under a drag's pointer is selected as if the pointer had moved over it.
  if (dragging_) {
    selectToPointer();
  }
}

ui::ScrollBar Screen::scrollBar() const {
  if (!window_ || !rows_) {
    return {};
  }
  const auto &configuration = window_->configuration();
  float height = configuration.height;
  float row = height / rows_;
  return ui::ScrollBar::in({0, 0, static_cast<float>(configuration.width), height},
                           height + row * scrollbackRows(), row * (scrollbackRows() - viewOffset_));
}

void Screen::damageBar() { dirtyBar_ = true; }

void Screen::setColors(const ui::Colors &colors) {
  if (colors_ == colors) {
    return;
  }
  // Selected cells are drawn in the appearance's selection colors, which cells do not record.
  if (selecting() &&
      (colors_.selection != colors.selection || colors_.selectionText != colors.selectionText)) {
    std::fill(painted_.begin(), painted_.end(), Painted{});
    repaint();
  }
  colors_ = colors;
  style_.colors = colors;
  layoutTables();
  damageBar();
}

Screen::Scheme Screen::Scheme::from(const settings::Value &entry) {
  Scheme scheme;
  auto color = [&entry](std::string_view key, uint32_t &into) {
    const auto *value = entry.find(key);
    if (auto parsed =
            value && value->isString() ? ui::parseColor(value->asString()) : std::nullopt) {
      into = *parsed;
    }
  };
  color("foreground", scheme.foreground);
  color("background", scheme.background);
  constexpr std::string_view kPalette[] = {
      "black",      "red",           "green",       "yellow",      "blue",        "magenta",
      "cyan",       "white",         "brightBlack", "brightRed",   "brightGreen", "brightYellow",
      "brightBlue", "brightMagenta", "brightCyan",  "brightWhite",
  };
  for (size_t index = 0; index < scheme.palette.size(); ++index) {
    color(kPalette[index], scheme.palette[index]);
  }
  return scheme;
}

void Screen::setScheme(const Scheme &scheme) {
  if (scheme_ == scheme) {
    return;
  }
  scheme_ = scheme;
  if (mode(Mode::kSchemeEvents)) {
    answerScheme();
  }
  // Cells name their colors, so every painted cell is now out of date though none changed, as is
  // what is beside a table.
  std::fill(painted_.begin(), painted_.end(), Painted{});
  std::fill(paintedTables_.begin(), paintedTables_.end(), PaintedTable{});
  pinned_ = {};
  repaint();
}

void Screen::setScrollback(uint32_t rows) {
  scrollback_ = rows;
  if (history_.size() <= rows) {
    return;
  }
  history_.erase(history_.begin(), history_.end() - rows);
  checkSelection();
  expireCommands();
  expireTables();
  if (viewOffset_ > scrollbackRows()) {
    lift();
    viewOffset_ = scrollbackRows();
  }
  repaint();
}

namespace {
ui::ScrollPart partAt(const ui::ScrollBar &bar, float x, float y) {
  if (!bar.shown || !bar.bar.contains(x, y)) {
    return ui::ScrollPart::None;
  }
  if (bar.up.contains(x, y)) {
    return ui::ScrollPart::Up;
  }
  if (bar.down.contains(x, y)) {
    return ui::ScrollPart::Down;
  }
  if (bar.thumb.contains(x, y)) {
    return ui::ScrollPart::Thumb;
  }
  return y < bar.thumb.y ? ui::ScrollPart::PageUp : ui::ScrollPart::PageDown;
}
} // namespace

bool Screen::arrowSunk() const {
  auto bar = scrollBar();
  return (heldPart_ == ui::ScrollPart::Up && bar.up.contains(pointerX_, pointerY_)) ||
         (heldPart_ == ui::ScrollPart::Down && bar.down.contains(pointerX_, pointerY_));
}

bool Screen::repeating() const {
  return heldPart_ == ui::ScrollPart::Up || heldPart_ == ui::ScrollPart::Down ||
         heldPart_ == ui::ScrollPart::PageUp || heldPart_ == ui::ScrollPart::PageDown;
}

bool Screen::stepBar() {
  auto before = viewOffset_;
  bool up = heldPart_ == ui::ScrollPart::Up || heldPart_ == ui::ScrollPart::PageUp;
  bool page = heldPart_ == ui::ScrollPart::PageUp || heldPart_ == ui::ScrollPart::PageDown;
  auto distance = static_cast<int64_t>(page && rows_ > 1 ? rows_ - 1 : 1);
  scrollView(up ? distance : -distance);
  return viewOffset_ != before;
}

bool Screen::repeat() {
  if (!repeating() || partAt(scrollBar(), pointerX_, pointerY_) != heldPart_) {
    return false;
  }
  return stepBar();
}

void Screen::cancelPointer() {
  dragging_ = false;
  leaveTable();
  stopPicking();
  if (heldPart_ != ui::ScrollPart::None || pointed_) {
    heldPart_ = ui::ScrollPart::None;
    pointed_ = false;
    pointerX_ = pointerY_ = -1;
    damageBar();
  }
}

void Screen::pointer(const window::Event &event, uint64_t now, bool extend) {
  using window::Input;
  if (event.kind == Input::kReset || event.kind == Input::kUnfocused) {
    cancelPointer();
    return;
  }
  if (event.kind == Input::kLeave) {
    leaveTable();
    pointed_ = false;
    pointerX_ = pointerY_ = -1;
    damageBar();
    if (hovered_ || pointedMark_) {
      hovered_ = 0;
      pointedMark_ = 0;
      repaint();
      showLinkTarget();
    }
    follow();
    return;
  }
  if (event.kind != Input::kMotion && event.kind != Input::kEnter && event.kind != Input::kButton) {
    return;
  }
  auto sunk = arrowSunk();
  pointerX_ = event.x;
  pointerY_ = event.y;
  auto bar = scrollBar();
  // A link shows where it goes before anyone follows it.
  auto link = dragging_ || picking_ || bar.bar.contains(pointerX_, pointerY_)
                  ? uint16_t(0)
                  : linkUnder(pointerX_, pointerY_);
  if (link != hovered_) {
    hovered_ = link;
    repaint();
    showLinkTarget();
  }
  // The mark of a finished command, whose menu a press opens, and the command pinned at the top,
  // which a press goes to.
  auto busy =
      dragging_ || heldPart_ != ui::ScrollPart::None || bar.bar.contains(pointerX_, pointerY_);
  auto pinned = !busy && overPinned(pointerX_, pointerY_);
  auto badge = busy || pinned || heldTable_ ? std::nullopt : badgeUnder(pointerX_, pointerY_);
  if (auto over = badge ? badge->command : 0; over != pointedMark_) {
    pointedMark_ = over;
    repaint();
  }
  follow();
  auto press = event.kind == Input::kButton && event.button == 1 && event.buttonAction == 1;
  if (press && badge) {
    clicks_ = 0;
    // One that closed the menu does not open it again.
    if (!event.dismissedPopup) {
      auto row = static_cast<uint32_t>(pointAt(pointerX_, pointerY_, true).line -
                                       (retired_ - viewOffset_));
      auto left = unitsOf(badge->first * cellWidth()), top = unitsOf(row * cellHeight());
      askedMark_ = {
          badge->command,
          {static_cast<int32_t>(left), static_cast<int32_t>(top),
           static_cast<uint32_t>(unitsOf(static_cast<uint32_t>(badge->text.size()) * cellWidth())),
           static_cast<uint32_t>(std::ceil(unitsOf(cellHeight())))}};
    }
    return;
  }
  if (pinned) {
    if (const auto *command = pinnedCommand(); press && command) {
      clicks_ = 0;
      jumped_ = command->prompt.line;
      reveal(*jumped_);
      repaint();
    }
    return;
  }
  auto part = partAt(bar, pointerX_, pointerY_);
  bool pointed = part != ui::ScrollPart::None;
  if (pointed != pointed_ || sunk != arrowSunk()) {
    pointed_ = pointed;
    damageBar();
  }

  if (pointerInTable(event, dragging_ || heldPart_ != ui::ScrollPart::None ||
                                bar.bar.contains(pointerX_, pointerY_))) {
    return;
  }

  // The button ordinals are drivers/pointer.capnp's left (1), press (1), release (0).
  if (event.kind == Input::kButton && event.button == 1 && event.buttonAction == 1 &&
      part == ui::ScrollPart::None && !bar.bar.contains(pointerX_, pointerY_)) {
    // A press in the text starts a selection, or with Shift extends one from the last press.
    // Presses close together in time and place select words and then lines.
    auto adjacent = !extend && clicks_ && now >= clickTime_ && now - clickTime_ <= kClickTime &&
                    std::abs(pointerX_ - clickX_) <= kClickSlop &&
                    std::abs(pointerY_ - clickY_) <= kClickSlop;
    clicks_ = adjacent ? clicks_ % 3 + 1 : 1;
    clickTime_ = now;
    clickX_ = pointerX_;
    clickY_ = pointerY_;
    // Shift extends from where the selection began, in the unit it began with.
    if (!extend || !anchored_ || anchorStart_.line < oldestLine()) {
      unit_ = clicks_ == 3 ? Unit::kLine : clicks_ == 2 ? Unit::kWord : Unit::kCharacter;
      clearSelection();
      std::tie(anchorStart_, anchorEnd_) =
          unitAt(pointAt(pointerX_, pointerY_, unit_ != Unit::kCharacter), unit_);
      anchored_ = true;
    }
    dragging_ = true;
    select(pointAt(pointerX_, pointerY_, unit_ != Unit::kCharacter));
    return;
  }
  if (event.kind == Input::kButton && event.button == 1) {
    if (event.buttonAction != 1) {
      // A click that selected nothing puts the cursor there, at a prompt.
      if (dragging_ && !extend && clicks_ == 1 && !selecting() &&
          std::abs(pointerX_ - clickX_) <= kClickSlop &&
          std::abs(pointerY_ - clickY_) <= kClickSlop) {
        moveCursorTo(pointAt(clickX_, clickY_, false));
      }
      dragging_ = false;
    }
    heldPart_ = event.buttonAction == 1 ? part : ui::ScrollPart::None;
    if (heldPart_ == ui::ScrollPart::Thumb) {
      grab_ = pointerY_ - bar.thumb.y;
    } else if (repeating()) {
      stepBar();
    }
    damageBar();
    return;
  }
  if (dragging_ && event.kind == Input::kMotion) {
    selectToPointer();
    return;
  }
  if (heldPart_ == ui::ScrollPart::Thumb && bar.shown) {
    auto travel = bar.channel.height - bar.thumb.height;
    if (travel > 0) {
      auto along = std::clamp(pointerY_ - grab_ - bar.channel.y, 0.0f, travel);
      auto offset = static_cast<uint32_t>(std::lround(along / travel * scrollbackRows()));
      scrollView(static_cast<int64_t>(scrollbackRows() - offset) - viewOffset_);
    }
  }
}

namespace {
// The pointer.capnp button ordinals as xterm numbers them: left, right, middle, and the two beside
// them, which come after the wheel's.
unsigned codeOf(uint16_t button) {
  constexpr unsigned kCodes[] = {3, 0, 2, 1, 128, 129};
  return button < std::size(kCodes) ? kCodes[button] : 3;
}
constexpr unsigned kMovedCode = 32;
constexpr unsigned kUpCode = 64, kDownCode = 65, kLeftCode = 66, kRightCode = 67;
constexpr int32_t kNotch = 120;
} // namespace

// The place told of is the last, reportedCell_. The older form is a character for each number,
// which ends at the 223rd column and does not say which button was released.
std::string Screen::pointerSequence(unsigned code, bool release) const {
  auto [column, row] = reportedCell_;
  if (mode(Mode::kMouseDecimal)) {
    return "\33[<" + std::to_string(code) + ";" + std::to_string(column + 1) + ";" +
           std::to_string(row + 1) + (release ? "m" : "M");
  }
  constexpr uint32_t kFirst = 32, kLast = 255;
  if (kFirst + column + 1 > kLast || kFirst + row + 1 > kLast) {
    return {};
  }
  auto character = [](uint32_t number) { return static_cast<char>(kFirst + number); };
  // A release keeps the modifiers, which are the bits between the button's.
  return std::string("\33[M") + character(release ? (code & 0x1c) | 3 : code) +
         character(column + 1) + character(row + 1);
}

bool Screen::reportPointer(const window::Event &event, Modifiers held, std::string &report) {
  using window::Input;
  auto motion = mode(Mode::kMouseMotion);
  auto drags = motion || mode(Mode::kMouseDrags);
  if ((!drags && !mode(Mode::kMousePresses)) || event.kind == Input::kReset) {
    reportedButton_ = 0;
    return false;
  }
  if (event.kind != Input::kButton && event.kind != Input::kMotion &&
      event.kind != Input::kScroll) {
    return false;
  }
  // What the program was told the start of, it is told the rest of.
  if (!reportedButton_) {
    auto own = dragging_ || heldPart_ != ui::ScrollPart::None || heldTable_;
    if (own || held.shift || viewOffset_ ||
        (event.kind != Input::kScroll && scrollBar().bar.contains(event.x, event.y))) {
      return false;
    }
  }
  auto place = pointAt(event.x, event.y, true);
  std::pair cell{place.column, static_cast<uint32_t>(place.line - (retired_ - viewOffset_))};
  auto modifiers = (held.shift ? 4u : 0u) + (held.alt ? 8u : 0u) + (held.control ? 16u : 0u);

  if (event.kind == Input::kScroll) {
    // A step for each notch, which programs move by several lines for.
    reportedCell_ = cell;
    auto steps = [&](int32_t &left, int32_t moved, unsigned more, unsigned less) {
      left += moved;
      for (; std::abs(left) >= kNotch; left += left > 0 ? -kNotch : kNotch) {
        report += pointerSequence((left > 0 ? more : less) + modifiers, false);
      }
    };
    steps(notchVertical_, event.scrollVertical, kUpCode, kDownCode);
    steps(notchHorizontal_, event.scrollHorizontal, kRightCode, kLeftCode);
    return true;
  }
  if (event.kind == Input::kButton) {
    auto press = event.buttonAction == 1;
    // Several buttons can be down, of which the last pressed is the one dragged with.
    reportedButton_ = press                             ? event.button
                      : event.button == reportedButton_ ? uint16_t(0)
                                                        : reportedButton_;
    reportedCell_ = cell;
    report = pointerSequence(codeOf(event.button) + modifiers, !press);
    return true;
  }
  if (cell != reportedCell_ && (reportedButton_ ? drags : motion)) {
    reportedCell_ = cell;
    report = pointerSequence(kMovedCode + codeOf(reportedButton_) + modifiers, false);
  }
  return true;
}

void Screen::blank(uint32_t row, uint32_t from, uint32_t to) {
  to = (to > columns_) ? columns_ : to;
  if (from >= to) {
    return;
  }

  unsplit(row, from);
  unsplit(row, to - 1);
  for (auto column = from; column < to; ++column) {
    cellAt(column, row) = blankCell();
  }
  // Erased to its end, the row's text no longer runs on to the next.
  if (to == columns_) {
    wrapped_[row] = false;
  }
  written(row);
}

void Screen::cleared() {
  if (primary_) {
    return;
  }
  cleared_ = retired_;
  if (!history_.empty()) {
    history_.back().wrapped = false;
  }
}

void Screen::blankRows(uint32_t row, uint32_t count) {
  auto last = row + count;
  last = (last > rows_) ? rows_ : last;

  for (; row < last; ++row) {
    for (uint32_t column = 0; column < columns_; ++column) {
      cellAt(column, row) = blankCell();
    }
    wrapped_[row] = false;
    written(row);
  }
}

void Screen::paint(uint32_t row) {
  if (const auto *block = blockAt(retired_ - viewOffset_ + row)) {
    paintTable(row, *block);
    return;
  }
  paintedTables_[row] = {};
  auto *painted = &painted_[static_cast<size_t>(row) * columns_];
  auto [selectedFrom, selectedTo] = selectedColumns(row);
  auto badge = badgeFor(row);
  auto jumped = jumpedRow(row);
  matchRow(row);
  auto wanted = [&](uint32_t column) {
    return Painted{shownCell(column, row, badge),
                   cursorShown_ && (cursorY_ == row) && (cursorX_ == column)
                       ? std::optional(cursorShape_)
                       : std::nullopt,
                   column >= selectedFrom && column < selectedTo,
                   true,
                   jumped && column == 0,
                   hovered_ && viewCellAt(column, row).link == hovered_,
                   matchedColumns_[column]};
  };

  for (uint32_t column = 0; column < columns_;) {
    if (painted[column] == wanted(column)) {
      ++column;
      continue;
    }
    auto first = column;
    for (; (column < columns_) && (painted[column] != wanted(column)); ++column) {
      painted[column] = wanted(column);
    }
    paintCells(row, first, column);
    dirtyRows_[row] = true;
  }
}

namespace {
// A color `percent` of the way to another.
uint32_t mixed(uint32_t from, uint32_t to, uint32_t percent) {
  auto part = [&](unsigned shift) {
    return (((from >> shift) & 0xff) * (100 - percent) + ((to >> shift) & 0xff) * percent) / 100
           << shift;
  };
  return part(16) | part(8) | part(0);
}

// Dim text, a way from its own color toward what is behind it.
uint32_t dimmed(uint32_t ink, uint32_t paper) { return mixed(ink, paper, 40); }
} // namespace

// Clipped to the character's cells by the caller. A line that repeats does so where the cells
// beside it leave off.
void Screen::paintUnderline(SkCanvas &canvas, Underline underline, uint32_t left, float top,
                            uint32_t span, const SkPaint &paint) const {
  auto scale = static_cast<float>(window_->configuration().scale) / window::kUnitScale;
  auto thickness = std::max(1.0f, std::round(scale));
  auto bottom = top + cellHeight();
  auto right = static_cast<float>(left + span * cellWidth());
  auto width = static_cast<float>(cellWidth());
  auto line = [&](float from, float to, float below) {
    canvas.drawRect(SkRect::MakeLTRB(from, below - thickness, to, below), paint);
  };
  switch (underline) {
  case Underline::kNone:
    return;
  case Underline::kSingle:
    line(left, right, bottom);
    return;
  case Underline::kDouble:
    line(left, right, bottom);
    line(left, right, bottom - 2 * thickness);
    return;
  case Underline::kCurly: {
    // A wave to a cell. A curve reaches half as far as the point that bends it.
    auto height = std::max(thickness, std::round(width / 6));
    auto middle = bottom - height - thickness / 2;
    SkPathBuilder wave;
    wave.moveTo(left, middle);
    for (float x = left; x < right; x += width) {
      wave.quadTo(x + width / 4, middle - 2 * height, x + width / 2, middle);
      wave.quadTo(x + width * 3 / 4, middle + 2 * height, x + width, middle);
    }
    auto stroke = paint;
    stroke.setStyle(SkPaint::kStroke_Style);
    stroke.setStrokeWidth(thickness);
    stroke.setAntiAlias(true);
    canvas.drawPath(wave.detach(), stroke);
    return;
  }
  case Underline::kDotted:
    for (float x = left - std::fmod(left, 2 * thickness); x < right; x += 2 * thickness) {
      line(x, x + thickness, bottom);
    }
    return;
  case Underline::kDashed:
    for (float x = left; x < right; x += width) {
      line(x, x + std::round(width * 0.6f), bottom);
    }
    return;
  }
}

void Screen::paintCells(uint32_t row, uint32_t first, uint32_t last) {
  auto &canvas = *surface_->getCanvas();
  auto top = static_cast<float>(row * cellHeight());

  // The last row owns the strip below it and the last column the strip beside it, so the strips
  // take the background of the cells next to them.
  auto bottom = static_cast<float>((row + 1 == rows_) ? height_ : (row + 1) * cellHeight());

  // A wide character is drawn by its first cell across both, so a run beginning at a tail starts
  // at its character, and one ending at a wide character takes its tail.
  if (first && viewCellAt(first, row).tail) {
    --first;
  }
  if (last < columns_ && last && viewCellAt(last - 1, row).wide) {
    ++last;
  }

  // A finished command's status is in cells of its own, though only for showing.
  auto badge = badgeFor(row);

  // Selected cells are drawn in the appearance's selection colors rather than their own.
  auto [selectedFrom, selectedTo] = selectedColumns(row);
  auto selected = [&](uint32_t column) { return column >= selectedFrom && column < selectedTo; };
  auto paper = [&](const Cell &cell) {
    return cell.reverse ? pixelFor(cell.foreground, scheme_.foreground)
                        : pixelFor(cell.background, scheme_.background);
  };
  auto ink = [&](const Cell &cell) {
    auto pixels = cell.reverse ? pixelFor(cell.background, scheme_.background)
                               : pixelFor(cell.foreground, scheme_.foreground);
    return cell.dim ? dimmed(pixels, paper(cell)) : pixels;
  };
  auto backgroundAt = [&](uint32_t column) {
    return selected(column)          ? colors_.selection
           : matchedColumns_[column] ? colors_.selectionRow
                                     : paper(shownCell(column, row, badge));
  };

  // Backgrounds first, a rectangle per run of one color, since most of a row is one color.
  SkPaint paint;
  for (uint32_t column = first; column < last;) {
    auto color = backgroundAt(column);
    auto start = column;
    while ((column < last) && (backgroundAt(column) == color)) {
      ++column;
    }
    auto right = (column == columns_) ? textWidth_ : column * cellWidth();
    paint.setColor(drawing::opaque(color));
    canvas.drawRect(SkRect::MakeLTRB(start * cellWidth(), top, right, bottom), paint);
  }

  for (uint32_t column = first; column < last; ++column) {
    const auto cell = shownCell(column, row, badge);
    auto lined = cell.underline != Underline::kNone || cell.struck;
    if ((cell.character == ' ' && !cell.marks && !lined) || cell.tail) {
      continue;
    }

    // Glyph overhang stays inside the character's cells: two for a wide character, unless the
    // screen has been narrowed to cut it.
    auto left = column * cellWidth();
    auto span = (cell.wide && column + 1 < columns_) ? 2 : 1;
    SkAutoCanvasRestore restore(&canvas, true);
    canvas.clipRect(SkRect::MakeXYWH(left, top, span * cellWidth(), cellHeight()));
    auto &text = cell.bold && boldText_ ? *boldText_ : *text_;
    auto color = drawing::opaque(selected(column)          ? colors_.selectionText
                                 : matchedColumns_[column] ? colors_.text
                                                           : ink(cell));
    auto scale = static_cast<float>(window_->configuration().scale) / window::kUnitScale;
    auto thickness = std::max(1.0f, std::round(scale));
    // A link is underlined, faintly until the pointer is over it or where the program underlines
    // it itself.
    if (cell.underline != Underline::kNone) {
      SkPaint line;
      line.setColor(cell.underlineInk && !selected(column) && !matchedColumns_[column]
                        ? drawing::opaque(pixelFor(underlineInks_[cell.underlineInk], 0))
                        : color);
      paintUnderline(canvas, cell.underline, left, top, span, line);
    } else if (cell.link) {
      SkPaint line;
      line.setColor(color);
      if (cell.link != hovered_) {
        line.setAlphaf(0.5f);
      }
      paintUnderline(canvas, Underline::kSingle, left, top, span, line);
    }
    if (cell.struck) {
      // Through the middle of a lower-case letter, about a third of the ascent up.
      SkPaint strike;
      strike.setColor(color);
      auto middle = top + cell_.baseline - std::round(cell_.baseline / 3.0f);
      canvas.drawRect(SkRect::MakeXYWH(left, middle, span * cellWidth(), thickness), strike);
    }

    // Italic text is the upright face slanted, since the installed monospace families have no
    // italic of their own. The slant turns about the middle of the letters, so they lean as far out
    // of the cell on the left as on the right.
    if (cell.italic) {
      constexpr float kSlant = 0.2f;
      auto baseline = top + cell_.baseline;
      canvas.translate(kSlant * (baseline - cell_.baseline / 2.0f), 0);
      canvas.skew(-kSlant, 0);
    }

    if (!cell.marks) {
      text.draw(canvas, cell.character, left, top + cell_.baseline, color);
      continue;
    }

    // A character with marks is shaped as one string, so each mark sits where the font puts it.
    std::string cluster;
    desktop::text::append(cluster, cell.character);
    for (auto mark : marks_[cell.marks]) {
      desktop::text::append(cluster, mark);
    }
    text.draw(canvas, std::string_view(cluster), left, top + cell_.baseline, color);
  }

  // Where a jump landed: a bar along the left of its prompt's row.
  if (first == 0 && jumpedRow(row)) {
    SkPaint bar;
    bar.setColor(drawing::opaque(colors_.selection));
    auto scale = static_cast<float>(window_->configuration().scale) / window::kUnitScale;
    canvas.drawRect(SkRect::MakeXYWH(0, top, std::max(2.0f, std::round(2 * scale)), cellHeight()),
                    bar);
  }

  if (cursorShown_ && (cursorY_ == row) && (cursorX_ >= first) && (cursorX_ < last)) {
    SkPaint inverse;
    inverse.setColor(SK_ColorWHITE);
    inverse.setBlendMode(SkBlendMode::kDifference);
    auto cell = SkRect::MakeXYWH(cursorX_ * cellWidth(), top, cellWidth(), cellHeight());
    auto scale = static_cast<float>(window_->configuration().scale) / window::kUnitScale;
    auto thickness = std::max(1.0f, std::round(2 * scale));
    if (cursorShape_ == CursorShape::kUnderline) {
      cell.fTop = cell.fBottom - thickness;
    } else if (cursorShape_ == CursorShape::kBar) {
      cell.fRight = cell.fLeft + thickness;
    }
    canvas.drawRect(cell, inverse);
  }
}

void Screen::render() {
  // Output may have changed the selected text, which ends the selection before it is painted, and
  // what the search found.
  checkSelection();
  updateFind();

  // The rows that stay on screen keep their pixels, moved up in one copy however many lines went
  // by. Their stale flags moved with their cells. Scrolling a whole screen or more leaves every row
  // stale, with nothing worth moving.
  if (scrolled_) {
    if (scrolled_ < rows_) {
      surface_->notifyContentWillChange(SkSurface::kRetain_ContentChangeMode);
      auto shift = static_cast<size_t>(scrolled_) * cellHeight() * stride_;
      auto kept = static_cast<size_t>(rows_ - scrolled_) * cellHeight() * stride_;
      std::memmove(pixels_, pixels_ + shift, kept);

      // The rows left at the bottom still hold what they did, which no longer has a cell.
      auto moved = painted_.begin() + static_cast<ptrdiff_t>(scrolled_) * columns_;
      auto left = std::move(moved, painted_.end(), painted_.begin());
      std::fill(left, painted_.end(), Painted{});
      auto tables = std::move(paintedTables_.begin() + scrolled_, paintedTables_.end(),
                              paintedTables_.begin());
      std::fill(tables, paintedTables_.end(), PaintedTable{});
    }
    scrolled_ = 0;
  }

  for (uint32_t row = 0; row < rows_; ++row) {
    if (staleRows_[row]) {
      staleRows_[row] = false;
      paint(row);
    }
  }
  if (dirtyBar_) {
    auto &canvas = *surface_->getCanvas();
    SkAutoCanvasRestore restore(&canvas, true);
    canvas.clipRect(SkRect::MakeLTRB(textWidth_, 0, width_, height_));
    canvas.clear(drawing::opaque(colors_.face));
    auto scale = static_cast<float>(window_->configuration().scale) / window::kUnitScale;
    canvas.scale(scale, scale);
    auto bar = scrollBar();
    ui::paintScrollBar(canvas, bar, colors_, pointed_, heldPart_, arrowSunk());
    // Where the commands that failed are in what the bar scrolls through.
    if (bar.shown) {
      constexpr float kTall = 2, kInset = 2;
      constexpr uint32_t kOnLight = 0xc00000, kOnDark = 0xff6060;
      SkPaint paint;
      paint.setColor(drawing::opaque(luminance(colors_.face) < 128 ? kOnDark : kOnLight));
      auto lines = static_cast<float>(endLine() - oldestLine());
      for (const auto &command : commands_) {
        if (command.end && command.status && commandFailed(*command.status)) {
          auto along = static_cast<float>(command.prompt.line - oldestLine()) / lines;
          auto y = std::round(bar.channel.y + along * (bar.channel.height - kTall));
          canvas.drawRect(
              SkRect::MakeXYWH(bar.channel.x + kInset, y, bar.channel.width - 2 * kInset, kTall),
              paint);
        }
      }
    }
  }
  showPinned();
}

void Screen::mark(uint32_t row) { staleRows_[row] = true; }

void Screen::written(uint32_t row) {
  if (!blocks_.empty()) {
    cutTable(retired_ + row);
  }
  dirty(row);
}

void Screen::dirty(uint32_t row) {
  if (!needle_.empty()) {
    findFrom_ = std::min(findFrom_, retired_ + row);
  }
  if (selecting() && retired_ + row >= start_.line && retired_ + row <= end_.line) {
    selectionTouched_ = true;
  }
  auto visible = row + viewOffset_;
  if (visible < rows_) {
    mark(visible);
  }
}

void Screen::unsplit(uint32_t row, uint32_t column) {
  if (column >= columns_) {
    return;
  }
  auto first = column;
  if (cellAt(column, row).tail && column) {
    first = column - 1;
  } else if (!cellAt(column, row).wide) {
    return;
  }
  for (auto at = first; at < first + 2 && at < columns_; ++at) {
    auto &cell = cellAt(at, row);
    cell = {.foreground = cell.foreground, .background = cell.background, .reverse = cell.reverse};
  }
}

void Screen::divide(uint32_t row, uint32_t column) {
  if (column < columns_ && cellAt(column, row).tail) {
    unsplit(row, column);
  }
}

Screen::Cell Screen::penCell(char32_t character) const {
  return {.character = character,
          .foreground = pen_.foreground,
          .background = pen_.background,
          .link = link_,
          .underlineInk = pen_.underlineInk,
          .underline = pen_.underline,
          .bold = pen_.bold,
          .dim = pen_.dim,
          .italic = pen_.italic,
          .struck = pen_.struck,
          .reverse = pen_.reverse};
}

void Screen::draw(char32_t character, int columns) {
  unsplit(y_, x_);
  if (columns == 2) {
    unsplit(y_, x_ + 1);
  }
  cellAt(x_, y_) = penCell(character);
  if (columns == 2) {
    cellAt(x_, y_).wide = true;
    cellAt(x_ + 1, y_) = penCell(U' ');
    cellAt(x_ + 1, y_).tail = true;
  }
  written(y_);
}

void Screen::join(char32_t mark) {
  // The character before the cursor: the one just written, which a pending line break leaves under
  // the cursor, or the one to its left. A mark with nothing before it on its line is dropped.
  uint32_t column = 0;
  if (pending_) {
    column = x_;
  } else if (x_) {
    column = x_ - 1;
  } else {
    return;
  }
  if (cellAt(column, y_).tail && column) {
    --column;
  }

  auto &cell = cellAt(column, y_);
  auto cluster = marks_[cell.marks] + mark;
  auto found = markIndices_.find(cluster);
  if (found == markIndices_.end()) {
    if (marks_.size() > UINT16_MAX) {
      return;
    }
    found = markIndices_.emplace(cluster, static_cast<uint16_t>(marks_.size())).first;
    marks_.push_back(cluster);
  }
  cell.marks = found->second;
  written(y_);
}

void Screen::moved() {
  if (!needle_.empty()) {
    findFrom_ = std::min(findFrom_, retired_);
  }
  if (selecting()) {
    selectionTouched_ = true;
  }
}

void Screen::shift(uint32_t first, uint32_t last, int64_t rows) {
  auto height = static_cast<int64_t>(last) - first;
  auto distance = std::clamp(rows, -height, height);
  if (!distance) {
    return;
  }
  auto up = distance > 0;
  auto count = static_cast<uint32_t>(up ? distance : -distance);
  auto kept = static_cast<uint32_t>(height) - count;
  auto from = first + (up ? count : 0), to = first + (up ? 0 : count);
  __builtin_memmove(&cells_[static_cast<size_t>(to) * columns_],
                    &cells_[static_cast<size_t>(from) * columns_],
                    static_cast<size_t>(kept) * columns_ * sizeof(Cell));
  std::vector<bool> carried(wrapped_.begin() + from, wrapped_.begin() + from + kept);
  std::copy(carried.begin(), carried.end(), wrapped_.begin() + to);
  blankRows(up ? last - count : first, count);

  // What a row at either edge ran on to is no longer after it.
  if (first) {
    wrapped_[first - 1] = false;
  }
  wrapped_[last - 1] = false;
  for (auto row = first; row < last; ++row) {
    dirty(row);
  }
}

void Screen::scroll() {
  auto whole = !marginTop_ && marginBottom_ == rows_;
  if (marginTop_ || (primary_ && !whole)) {
    scrollBy(1);
    return;
  }
  if (!whole) {
    // Text over rows a program keeps in place at the bottom goes into history as it would without
    // them. Lines are numbered from the top of the screen, so those rows' numbers change.
    remember(0);
    shift(0, marginBottom_, 1);
    moved();
    repaint();
    return;
  }

  auto browsing = viewOffset_ != 0;
  auto previousOffset = viewOffset_;
  if (primary_) {
    moved();
  } else {
    remember(0);
  }
  __builtin_memmove(cells_.data(), cells_.data() + columns_,
                    static_cast<size_t>(columns_) * (rows_ - 1) * sizeof(Cell));
  wrapped_.erase(wrapped_.begin());
  wrapped_.push_back(false);

  if (browsing) {
    // Incrementing the offset keeps the same rows in view, including any live rows at its foot.
    // At the history limit, the oldest viewed row expires and the whole view moves forward.
    if (viewOffset_ == previousOffset) {
      repaint();
    }
    blankRows(rows_ - 1, 1);
    return;
  }
  staleRows_.erase(staleRows_.begin());
  staleRows_.push_back(false);
  scrolled_ = (scrolled_ < rows_) ? scrolled_ + 1 : rows_;

  // Every row moved on screen, whether or not it needs painting.
  dirtyRows_.assign(rows_, true);
  blankRows(rows_ - 1, 1);
}

void Screen::down() {
  if (y_ + 1 == marginBottom_) {
    scroll();
  } else if (y_ + 1 < rows_) {
    ++y_;
  }
}

void Screen::newline() {
  x_ = 0;
  down();
}

void Screen::put(char32_t character) {
  lift();

  switch (character) {
  // Keeps the column: a program's newline comes after a carriage return unless it asked for its
  // output as it is. See services/terminal.md#pseudoterminals.
  case '\n':
    pending_ = false;
    down();
    return;

  case '\r':
    pending_ = false;
    x_ = 0;
    return;

  case '\t':
    moveByTabs(1);
    return;

  case '\b':
    // Moves without erasing, as a terminal's backspace does: it is the `le` capability line editors
    // use to move left, and erasing is the caller sending "\b \b". Wrapping back to the end of the
    // previous line is the `bw` capability, which lets Backspace undo a character that wrapped.
    pending_ = false;
    if (x_) {
      --x_;
    } else if (y_) {
      --y_;
      x_ = columns_ - 1;
    }
    return;

  default:
    break;
  }

  // Columns as the writing program counts them (see library/text.md): a combining mark takes none
  // and joins the character before it, and a character wcwidth() cannot place takes one.
  auto columns = wcwidth(static_cast<wchar_t>(character));
  if (columns == 0) {
    join(character);
    return;
  }
  columns = (columns == 2 && columns_ > 1) ? 2 : 1;

  // The deferred line break from the last glyph, taken now that something follows it. A screen
  // filled to its last cell has not scrolled yet, because a line ends when something follows it
  // rather than when it reaches the edge; a program filling the bottom row (such as a status line)
  // never asked for scrolling.
  if (pending_) {
    pending_ = false;
    wrapped_[y_] = true;
    newline();
  }

  // A wide character never straddles the edge: one that would starts the next line, as xterm does,
  // or takes the last two columns when lines do not wrap.
  if (columns == 2 && x_ + 1 >= columns_) {
    if (mode(Mode::kWrap)) {
      unsplit(y_, x_);
      cellAt(x_, y_) = blankCell();
      cellAt(x_, y_).spare = true;
      written(y_);
      wrapped_[y_] = true;
      newline();
    } else {
      x_ = columns_ - 2;
    }
  }

  if (mode(Mode::kInsert)) {
    insertCells(static_cast<unsigned>(columns));
  }
  draw(character, columns);

  if (x_ + columns < columns_) {
    x_ += columns;
  } else {
    x_ = columns_ - 1;
    pending_ = mode(Mode::kWrap);
  }
}

void Screen::moveBy(int columns, int rows) {
  lift();
  pending_ = false;

  // A margin stops vertical motion toward it, but not motion that began past it.
  auto top = y_ >= marginTop_ ? marginTop_ : 0;
  auto bottom = y_ < marginBottom_ ? marginBottom_ : rows_;
  x_ = static_cast<uint32_t>(
      std::clamp(static_cast<int64_t>(x_) + columns, int64_t(0), int64_t(columns_) - 1));
  y_ = static_cast<uint32_t>(
      std::clamp(static_cast<int64_t>(y_) + rows, int64_t(top), int64_t(bottom) - 1));
}

void Screen::moveTo(unsigned row, unsigned column) {
  lift();
  pending_ = false;
  x_ = (column >= columns_) ? columns_ - 1 : column;
  y_ = (row >= rows_) ? rows_ - 1 : row;
}

void Screen::moveToColumn(unsigned column) {
  lift();
  pending_ = false;
  x_ = (column >= columns_) ? columns_ - 1 : column;
}

void Screen::answerCursor() {
  answer("\33[" + std::to_string(y_ + 1) + ";" + std::to_string(x_ + 1) + "R");
}

void Screen::moveToRow(unsigned row) {
  lift();
  pending_ = false;
  y_ = (row >= rows_) ? rows_ - 1 : row;
}

void Screen::moveByTabs(int stops) {
  lift();
  pending_ = false;
  // Back from within a stop's columns is to that stop.
  auto stop = static_cast<int64_t>(stops < 0 ? (x_ + kTabWidth - 1) / kTabWidth : x_ / kTabWidth);
  x_ = static_cast<uint32_t>(
      std::clamp((stop + stops) * kTabWidth, int64_t(0), int64_t(columns_) - 1));
}

void Screen::saveCursor() { saved_ = {x_, y_, pen_}; }

void Screen::restoreCursor() {
  moveTo(saved_.y, saved_.x);
  pen_ = saved_.pen;
}

void Screen::eraseCells(unsigned count) {
  lift();
  pending_ = false;
  blank(y_, x_, x_ + std::min<uint32_t>(count, columns_ - x_));
}

void Screen::insertCells(unsigned count) {
  lift();
  pending_ = false;
  auto inserted = std::min<uint32_t>(count, columns_ - x_);
  divide(y_, x_);
  auto *row = &cellAt(0, y_);
  row[columns_ - 1].spare = false;
  __builtin_memmove(row + x_ + inserted, row + x_,
                    static_cast<size_t>(columns_ - x_ - inserted) * sizeof(Cell));
  // A wide character pushed half off the edge is gone.
  if (row[columns_ - 1].wide) {
    row[columns_ - 1] = blankCell();
  }
  std::fill_n(row + x_, inserted, blankCell());
  wrapped_[y_] = false;
  written(y_);
}

void Screen::deleteCells(unsigned count) {
  lift();
  pending_ = false;
  auto deleted = std::min<uint32_t>(count, columns_ - x_);
  divide(y_, x_);
  divide(y_, x_ + deleted);
  auto *row = &cellAt(0, y_);
  row[columns_ - 1].spare = false;
  __builtin_memmove(row + x_, row + x_ + deleted,
                    static_cast<size_t>(columns_ - x_ - deleted) * sizeof(Cell));
  std::fill_n(row + columns_ - deleted, deleted, blankCell());
  wrapped_[y_] = false;
  written(y_);
}

void Screen::setMargins(unsigned first, unsigned last) {
  last = std::min(last, rows_);
  if (first + 1 >= last) {
    return;
  }
  marginTop_ = first;
  marginBottom_ = last;
  moveTo(0, 0);
}

void Screen::index() {
  lift();
  pending_ = false;
  down();
}

void Screen::reverseIndex() {
  lift();
  pending_ = false;
  if (y_ == marginTop_) {
    scrollBy(-1);
  } else if (y_) {
    --y_;
  }
}

void Screen::scrollBy(int rows) {
  lift();
  // Commands marked and tables on rows that move would no longer be where they were.
  dropCommands({retired_ + marginTop_, 0}, {retired_ + marginBottom_, 0});
  cutTables(marginTop_, marginBottom_);
  shift(marginTop_, marginBottom_, rows);
}

void Screen::insertLines(unsigned count) {
  if (y_ < marginTop_ || y_ >= marginBottom_) {
    return;
  }
  lift();
  pending_ = false;
  x_ = 0;
  dropCommands({retired_ + y_, 0}, {retired_ + marginBottom_, 0});
  cutTables(y_, marginBottom_);
  shift(y_, marginBottom_, -static_cast<int64_t>(count));
}

void Screen::deleteLines(unsigned count) {
  if (y_ < marginTop_ || y_ >= marginBottom_) {
    return;
  }
  lift();
  pending_ = false;
  x_ = 0;
  dropCommands({retired_ + y_, 0}, {retired_ + marginBottom_, 0});
  cutTables(y_, marginBottom_);
  shift(y_, marginBottom_, count);
}

void Screen::eraseLine(desktop::terminal::Erase what) {
  lift();
  pending_ = false;

  switch (what) {
  case desktop::terminal::Erase::kToEnd:
    blank(y_, x_, columns_);
    return;
  case desktop::terminal::Erase::kToStart:
    blank(y_, 0, x_ + 1);
    return;
  case desktop::terminal::Erase::kAll:
    blank(y_, 0, columns_);
    return;
  }
}

void Screen::eraseDisplay(desktop::terminal::Erase what) {
  lift();
  pending_ = false;

  // What it erases held any commands on it. An erase leaves history alone, so only live lines.
  Point here{retired_ + y_, x_}, first{retired_, 0}, last{endLine(), 0};
  switch (what) {
  case desktop::terminal::Erase::kToEnd:
    dropCommands(here, last);
    blank(y_, x_, columns_);
    blankRows(y_ + 1, rows_ - y_ - 1);
    if (here == first) {
      cleared();
    }
    return;

  case desktop::terminal::Erase::kToStart:
    dropCommands(first, here);
    blankRows(0, y_);
    blank(y_, 0, x_ + 1);
    return;

  case desktop::terminal::Erase::kAll:
    dropCommands(first, last);
    blankRows(0, rows_);
    cleared();
    return;
  }
}

void Screen::setForeground(desktop::terminal::Color color) { pen_.foreground = inkFor(color); }

void Screen::setBackground(desktop::terminal::Color color) { pen_.background = inkFor(color); }

void Screen::resetForeground() { pen_.foreground = kDefaultInk; }

void Screen::resetBackground() { pen_.background = kDefaultInk; }

void Screen::setStyle(Style style, bool enabled) {
  switch (style) {
  case Style::kBold:
    pen_.bold = enabled;
    return;
  case Style::kDim:
    pen_.dim = enabled;
    return;
  case Style::kItalic:
    pen_.italic = enabled;
    return;
  case Style::kReverse:
    pen_.reverse = enabled;
    return;
  case Style::kStruck:
    pen_.struck = enabled;
    return;
  }
}

void Screen::setUnderlineColor(desktop::terminal::Color color) {
  auto ink = inkFor(color);
  auto known = std::ranges::find(underlineInks_, ink);
  if (known == underlineInks_.end()) {
    if (underlineInks_.size() == kMaximumUnderlineInks) {
      pen_.underlineInk = 0;
      return;
    }
    known = underlineInks_.insert(known, ink);
  }
  pen_.underlineInk = static_cast<uint8_t>(known - underlineInks_.begin());
}

void Screen::setKeyboard(unsigned flags) {
  if (keyboard_.empty()) {
    keyboard_.push_back(0);
  }
  keyboard_.back() = flags;
}

void Screen::pushKeyboard(unsigned flags) {
  if (keyboard_.size() == kMaximumKeyboards) {
    keyboard_.erase(keyboard_.begin());
  }
  keyboard_.push_back(flags);
}

void Screen::popKeyboard(unsigned count) {
  keyboard_.resize(keyboard_.size() - std::min<size_t>(count, keyboard_.size()));
}

void Screen::setCursorShape(CursorShape shape) {
  // Drawn in its new shape when output is next presented; see show().
  if (shape != cursorShape_) {
    lift();
    cursorShape_ = shape;
  }
}

namespace {
desktop::terminal::Color colorOf(uint32_t pixels) {
  return {static_cast<uint8_t>(pixels >> 16), static_cast<uint8_t>(pixels >> 8),
          static_cast<uint8_t>(pixels)};
}
} // namespace

desktop::terminal::Color Screen::defaultForeground() const { return colorOf(scheme_.foreground); }

desktop::terminal::Color Screen::defaultBackground() const { return colorOf(scheme_.background); }

void Screen::answerScheme() { answer(scheme_.isDark() ? "\33[?997;1n" : "\33[?997;2n"); }

void Screen::setMode(Mode mode, bool enabled) {
  if (mode == Mode::kAlternateScreen) {
    if (enabled && !primary_) {
      enterAlternate();
    } else if (!enabled && primary_) {
      leaveAlternate();
    }
    return;
  }
  modes_ = enabled ? modes_ | bitOf(mode) : modes_ & ~bitOf(mode);
  if (mode == Mode::kWrap) {
    pending_ = pending_ && enabled;
  } else if (mode == Mode::kCursorVisible && !enabled) {
    // Shown again when output is next presented; see show().
    lift();
  } else if (mode == Mode::kSynchronized) {
    heldUntil_ = monotonicMicroseconds() + kHeldAtMost;
  }
}

void Screen::reset() {
  setMode(Mode::kAlternateScreen, false);
  modes_ = kModesAtFirst;
  keyboard_.clear();
  setCursorShape(CursorShape::kBlock);
  marginTop_ = 0;
  marginBottom_ = rows_;
  pen_ = {};
  link_ = 0;
  eraseDisplay(Erase::kAll);
  moveTo(0, 0);
  saved_ = {};
  reports_.reset();
}

void Screen::leaveText() {
  lift();
  cancelPointer();
  clearSelection();
  anchored_ = false;
  hovered_ = 0;
  removeOverlay(linkTarget_);
  over_.clear();
  followed_.clear();
  jumped_.reset();
  matches_.clear();
  currentMatch_.reset();
  viewOffset_ = 0;
  pending_ = false;
}

void Screen::enterAlternate() {
  leaveText();
  drewApart_ = true;
  primary_ = Primary{std::move(cells_),
                     std::move(wrapped_),
                     std::move(history_),
                     std::move(commands_),
                     std::move(blocks_),
                     columns_,
                     rows_,
                     x_,
                     y_,
                     saved_,
                     std::exchange(keyboard_, {})};
  history_.clear();
  commands_.clear();
  blocks_.clear();
  saved_ = {};
  cells_.assign(static_cast<size_t>(columns_) * rows_, blankCell());
  wrapped_.assign(rows_, false);
  marginTop_ = 0;
  marginBottom_ = rows_;
  findFrom_ = needle_.empty() ? kNoLine : oldestLine();
  repaint();
}

void Screen::leaveAlternate() {
  leaveText();
  auto columns = columns_, rows = rows_;
  auto primary = std::move(*primary_);
  primary_.reset();
  cells_ = std::move(primary.cells);
  wrapped_ = std::move(primary.wrapped);
  history_ = std::move(primary.history);
  commands_ = std::move(primary.commands);
  blocks_ = std::move(primary.blocks);
  columns_ = primary.columns;
  rows_ = primary.rows;
  x_ = primary.x;
  y_ = primary.y;
  saved_ = primary.saved;
  keyboard_ = std::move(primary.keyboard);
  marginTop_ = 0;
  marginBottom_ = rows_;
  // The window, or how much is kept, may have changed while the program had its own screen.
  refit(columns, rows);
  setScrollback(scrollback_);
  expireTables();
  layoutTables();
  findFrom_ = needle_.empty() ? kNoLine : oldestLine();
  repaint();
}

void Screen::lift() {
  if (!cursorShown_) {
    return;
  }

  cursorShown_ = false;
  mark(cursorY_);
}

void Screen::place() {
  if (viewOffset_ || !mode(Mode::kCursorVisible)) {
    lift();
    return;
  }
  if (cursorShown_ && (cursorX_ == x_) && (cursorY_ == y_)) {
    return;
  }

  lift();
  cursorShown_ = true;
  cursorX_ = x_;
  cursorY_ = y_;
  mark(cursorY_);
}

namespace {
// What a program writes is any bytes, while a window's title and the clipboard's text must be
// UTF-8, so what is not becomes U+FFFD as on screen.
std::string validText(std::string_view bytes) {
  std::string valid;
  valid.reserve(bytes.size());
  for (size_t offset = 0; offset < bytes.size();) {
    desktop::text::append(valid, desktop::text::next(bytes, offset));
  }
  return valid;
}
} // namespace

void Screen::setTitle(std::string_view title) { title_ = validText(title); }

void Screen::setClipboard(std::string_view text) { copied_ = validText(text); }

desktop::base::Async<bool> Screen::flush() {
  if (!valid()) {
    co_return false;
  }
  // One flush at a time. The compositor answers a commit once the frame reaches the screen, and
  // more than one coroutine draws here: a caller's write and a key are separate, and a key can
  // arrive while a write is waiting. The commit in progress carries whatever the other marked, so a
  // second caller has nothing left to do. Pending titles are carried by the same loop.
  if (flushing_) {
    co_return true;
  }

  flushing_ = true;
  auto everything = true;

  // Repeat for anything changed while a request was in flight, until a pass finds nothing. Nothing
  // can change between that pass and clearing the flag, since neither is a suspension point.
  for (auto pushed = true; pushed;) {
    pushed = false;

    while (title_) {
      auto title = std::move(*title_);
      title_.reset();
      if (!co_await window_->setTitle(title)) {
        everything = false;
        break;
      }
    }
    if (!everything) {
      break;
    }
    // What a program holds back waits for the end of it, when the Terminal shows it again.
    if (mode(Mode::kSynchronized)) {
      break;
    }
    // Painted before leasing a frame, so cells rewritten with what they already showed are found
    // to change nothing without taking a buffer and dropping it, which costs the buffer its age.
    render();
    auto marked = [](bool flag) { return flag; };
    if (!dirtyBar_ && std::ranges::none_of(dirtyRows_, marked) && overlayDamage_.empty()) {
      break;
    }

    auto frame = co_await window_->acquire();
    if (!frame.valid()) {
      everything = false;
      break;
    }
    if (frame.configuration().generation != imageGeneration_) {
      if (!resize()) {
        everything = false;
        break;
      }
      if (cursorWanted_) {
        place();
      }
    }
    // Acquisition can suspend. Paint, then capture pixels and dirty rows together afterwards, but
    // for cells a program has begun to hold back since, which are not whole.
    if (!mode(Mode::kSynchronized)) {
      render();
    }
    const auto generation = imageGeneration_;
    const auto layout = layouts_;

    // One rectangle per run of changed rows, in one commit. Rows far apart become separate
    // rectangles rather than one spanning everything between, since a screen editor redraws the
    // cursor line and the status line at the bottom and nothing in between.
    //
    // One message for all runs, since a commit carries a list and a frame split across messages
    // could be shown partially.
    std::vector<desktop::window::Rectangle> damage;

    for (uint32_t row = 0; row < rows_;) {
      if (!dirtyRows_[row]) {
        ++row;
        continue;
      }

      auto first = row;
      while ((row < rows_) && dirtyRows_[row]) {
        ++row;
      }

      // Marked clean before the round trip rather than after: a row drawn during the round trip is
      // not in this frame, and clearing it afterward would leave it stale on screen.
      for (auto carried = first; carried < row; ++carried) {
        dirtyRows_[carried] = false;
      }

      // Extends to the edge when the run includes the last row, since the last row owns the strip
      // below it, the same rule blank() applies horizontally, so a full-screen erase leaves no band
      // of old background at the bottom.
      auto top = first * cellHeight();
      auto bottom = (row == rows_) ? height_ : row * cellHeight();

      damage.push_back({0, static_cast<int32_t>(top), textWidth_, bottom - top});
    }

    if (dirtyBar_) {
      dirtyBar_ = false;
      damage.push_back({static_cast<int32_t>(textWidth_), 0, width_ - textWidth_, height_});
    }
    damage.insert(damage.end(), overlayDamage_.begin(), overlayDamage_.end());
    overlayDamage_.clear();
    // Cells rewritten with what they already showed change no pixels, and need no frame.
    if (damage.empty()) {
      pushed = title_.has_value();
      continue;
    }

    copy(frame, damage);
    auto result = co_await window_->commit(std::move(frame), damage.data(), damage.size());
    if (result != desktop::window::CommitResult::kPresented) {
      // The image may have resized during presentation; old damage cannot describe it.
      dirtyRows_.assign(rows_, true);
      damageBar();
      if (result == desktop::window::CommitResult::kReconfigured) {
        if (imageGeneration_ != window_->configuration().generation && !resize()) {
          everything = false;
          break;
        }
        if (cursorWanted_) {
          place();
        }
        pushed = true;
        continue;
      }
      everything = false;
      break;
    }
    if (generation != imageGeneration_) {
      dirtyRows_.assign(rows_, true);
      damageBar();
    }
    if (layout == layouts_) {
      committed_.push_back(std::move(damage));
      if (committed_.size() > kDamageHistory) {
        committed_.pop_front();
      }
    }

    pushed = true;
  }

  flushing_ = false;
  co_return everything;
}

void Screen::copy(const window::Frame &into, const std::vector<window::Rectangle> &damage) {
  const auto surface = into.surface();
  const auto age = into.age();
  if (age == 0 || age - 1 > committed_.size()) {
    for (uint32_t y = 0; y < height_; ++y) {
      std::memcpy(surface.rowAt(y), rowAt(y), static_cast<size_t>(width_) * 4);
    }
    placeOverlays(surface);
    return;
  }

  // Each pixel row once, from the leftmost to the rightmost changed pixel in it, since the same
  // rows are often damaged by consecutive commits and the row and scrollbar areas meet.
  std::vector<std::pair<uint32_t, uint32_t>> spans(height_, {width_, 0});
  auto cover = [&](const std::vector<window::Rectangle> &areas) {
    for (const auto &area : areas) {
      // A screen's damage is never left of or above it.
      auto left = static_cast<uint32_t>(area.x);
      auto right = std::min(left + area.width, width_);
      auto bottom = std::min(static_cast<uint32_t>(area.y) + area.height, height_);
      for (auto y = static_cast<uint32_t>(area.y); y < bottom; ++y) {
        spans[y].first = std::min(spans[y].first, left);
        spans[y].second = std::max(spans[y].second, right);
      }
    }
  };
  cover(damage);
  for (auto missed = committed_.end() - (age - 1); missed != committed_.end(); ++missed) {
    cover(*missed);
  }
  for (uint32_t y = 0; y < height_; ++y) {
    auto [left, right] = spans[y];
    if (left < right) {
      std::memcpy(surface.rowAt(y) + left, rowAt(y) + left, static_cast<size_t>(right - left) * 4);
    }
  }
  placeOverlays(surface);
}

void Screen::placeOverlays(const window::Surface &surface) {
  for (const auto *overlay : {&linkTarget_, &pinnedRow_, &panel_}) {
    if (!overlay->width || overlay->x >= width_ || overlay->y >= height_) {
      continue;
    }
    auto bottom = std::min(overlay->y + overlay->height, height_);
    auto copied = std::min(overlay->x + overlay->width, width_) - overlay->x;
    for (auto y = overlay->y; y < bottom; ++y) {
      std::memcpy(surface.rowAt(y) + overlay->x,
                  overlay->pixels.data() + static_cast<size_t>(y - overlay->y) * overlay->width,
                  static_cast<size_t>(copied) * 4);
    }
  }
}

SkCanvas *Screen::placeOverlay(Overlay &overlay, uint32_t x, uint32_t y, uint32_t width,
                               uint32_t height) {
  removeOverlay(overlay);
  width = x < width_ ? std::min(width, width_ - x) : 0;
  height = y < height_ ? std::min(height, height_ - y) : 0;
  if (!width || !height) {
    return nullptr;
  }
  overlay.x = x;
  overlay.y = y;
  overlay.width = width;
  overlay.height = height;
  overlay.pixels.assign(static_cast<size_t>(width) * height, 0);
  overlay.surface = drawing::wrapRaster({overlay.pixels.data(), width, height, width * 4});
  overlayDamage_.push_back({static_cast<int32_t>(x), static_cast<int32_t>(y), width, height});
  return overlay.surface ? overlay.surface->getCanvas() : nullptr;
}

void Screen::removeOverlay(Overlay &overlay) {
  if (overlay.width) {
    overlayDamage_.push_back({static_cast<int32_t>(overlay.x), static_cast<int32_t>(overlay.y),
                              overlay.width, overlay.height});
  }
  overlay.width = overlay.height = 0;
  overlay.surface.reset();
  overlay.pixels.clear();
}

std::pair<std::string, uint32_t> Screen::fitted(std::string_view text, uint32_t available) {
  std::string shown;
  uint32_t columns = 0;
  // Where it is cut to leave a column for the ellipsis.
  size_t cut = 0;
  uint32_t kept = 0;
  for (size_t offset = 0; available && offset < text.size();) {
    auto character = desktop::text::next(text, offset);
    auto width = wcwidth(static_cast<wchar_t>(character));
    auto takes = width < 0 ? 1u : static_cast<uint32_t>(width);
    if (columns + takes > available) {
      shown.resize(cut);
      desktop::text::append(shown, U'\u2026');
      return {std::move(shown), kept + 1};
    }
    desktop::text::append(shown, character);
    columns += takes;
    if (columns < available) {
      cut = shown.size();
      kept = columns;
    }
  }
  return {std::move(shown), columns};
}

// In the text's own colors, a little toward the text's from what is behind it, over a rule.
void Screen::showPinned() {
  const auto *command = pinnedCommand();
  Pinned wanted;
  if (command) {
    wanted = {command->serial, command->end.has_value(), overPinned(pointerX_, pointerY_)};
  }
  if (wanted == pinned_ && (wanted.command != 0) == (pinnedRow_.width != 0)) {
    return;
  }
  pinned_ = wanted;
  removeOverlay(pinnedRow_);
  if (!command) {
    return;
  }
  auto *canvas = placeOverlay(pinnedRow_, 0, 0, textWidth_, cellHeight() + 1);
  if (!canvas) {
    return;
  }
  canvas->clear(drawing::opaque(mixed(scheme_.background, scheme_.foreground, 15)));
  SkPaint rule;
  rule.setColor(drawing::opaque(mixed(scheme_.background, scheme_.foreground, 40)));
  canvas->drawRect(SkRect::MakeXYWH(0, cellHeight(), textWidth_, 1), rule);

  auto draw = [&](uint32_t column, std::u32string_view characters, uint32_t color) {
    std::string text;
    for (auto character : characters) {
      desktop::text::append(text, character);
    }
    text_->draw(*canvas, std::string_view(text), column * cellWidth(), cell_.baseline,
                drawing::opaque(color));
  };
  auto room = columns_;
  if (command->end && command->status) {
    auto badge = badgeOf(*command);
    auto length = static_cast<uint32_t>(badge.text.size());
    if (columns_ > length + 2) {
      room = columns_ - length - 1;
      std::u32string_view text = badge.text;
      draw(room, text.substr(0, badge.quiet), scheme_.palette[8]);
      draw(room + static_cast<uint32_t>(badge.quiet), text.substr(badge.quiet),
           pixelFor(badge.ink, scheme_.foreground));
    }
  }
  // Its first line, a column clear of either.
  auto typed = typedFor(*command);
  auto line = typed.substr(0, typed.find('\n'));
  if (line.size() < typed.size()) {
    line += " \u2026";
  }
  auto [shown, across] = fitted(line, room > 1 ? room - 1 : 0);
  text_->draw(*canvas, std::string_view(shown), 0, cell_.baseline,
              drawing::opaque(scheme_.foreground));
  if (wanted.pointed) {
    SkPaint under;
    under.setColor(drawing::opaque(scheme_.foreground));
    canvas->drawRect(SkRect::MakeXYWH(0, cellHeight() - 1, across * cellWidth(), 1), under);
  }
}

void Screen::showLinkTarget() {
  if (!picking_) {
    showNote(links_[hovered_]);
  }
}

void Screen::showNote(std::string_view note) {
  removeOverlay(linkTarget_);
  if (note.empty() || !text_) {
    return;
  }
  auto pad = cellWidth() / 2;
  auto available = (textWidth_ > 2 * pad ? textWidth_ - 2 * pad : 0) / cellWidth();
  auto [shown, characters] = fitted(note, available);
  auto height = cellHeight() + 2;
  auto *canvas = placeOverlay(linkTarget_, 0, height_ > height ? height_ - height : 0,
                              characters * cellWidth() + 2 * pad, height);
  if (!canvas) {
    return;
  }
  canvas->clear(drawing::opaque(colors_.face));
  SkPaint rule;
  rule.setColor(drawing::opaque(colors_.shadow));
  canvas->drawRect(SkRect::MakeWH(linkTarget_.width, 1), rule);
  canvas->drawRect(SkRect::MakeXYWH(linkTarget_.width - 1, 0, 1, linkTarget_.height), rule);
  text_->draw(*canvas, std::string_view(shown), pad, 1 + cell_.baseline,
              drawing::opaque(colors_.text));
}

desktop::base::Async<bool> Screen::show(bool cursor) {
  cursorWanted_ = cursor;
  if (mode(Mode::kSynchronized)) {
    co_return true;
  }
  if (cursor) {
    place();
  } else {
    lift();
  }
  auto shown = co_await flush();
  // Once output pauses, like the cursor, so a program drawing a screen moves it once.
  if (auto at = caret(); shown && cursor && at != caret_) {
    caret_ = at;
    (void)co_await window_->setCaret(at);
  }
  co_return shown;
}

window::Rectangle Screen::caret() const {
  if (!panelCaret_.empty()) {
    return panelCaret_;
  }
  if (viewOffset_) {
    return {};
  }
  using desktop::window::logicalFor;
  auto scale = window_->configuration().scale;
  auto edge = [scale](uint32_t pixels) { return static_cast<int32_t>(logicalFor(pixels, scale)); };
  auto x = edge(x_ * cellWidth()), y = edge(y_ * cellHeight());
  return {x, y, static_cast<uint32_t>(edge((x_ + 1) * cellWidth()) - x),
          static_cast<uint32_t>(edge((y_ + 1) * cellHeight()) - y)};
}

bool Screen::resize() {
  const auto configuration = window_->configuration();
  if (!window_->valid() || !configuration.pixelWidth() || !configuration.pixelHeight()) {
    return false;
  }
  // The new image has nothing in it to go on showing.
  setMode(Mode::kSynchronized, false);

  // The faces first, since everything below is measured in cells and the scale determines a cell's
  // pixel size. A cell has a physical size: the same text on a denser screen uses more pixels, not
  // more characters.
  //
  // Recreated rather than kept, since each has one size. Shared metrics keep the grid stable when
  // a program changes weight.
  auto pixels = desktop::window::emPixels(fontSize_, configuration.scale);
  text_ = drawing::Text::open(family_, boldBase_, pixels);
  boldText_ = boldBase_ ? nullptr : drawing::Text::open(family_, true, pixels);
  if (!text_) {
    desktop::base::logError("No font to draw cells with.");
    return false;
  }

  auto metrics = text_->metrics();
  if (boldText_) {
    const auto &bold = boldText_->metrics();
    metrics.advance = std::max(metrics.advance, bold.advance);
    metrics.ascent = std::max(metrics.ascent, bold.ascent);
    metrics.descent = std::max(metrics.descent, bold.descent);
    metrics.lineHeight =
        std::max({metrics.lineHeight, bold.lineHeight, metrics.ascent + metrics.descent});
  }
  cell_.width = metrics.advance;
  cell_.height = metrics.lineHeight;

  // The glyph position within the cell, centered on the ink rather than the line, so a face with
  // interline spacing puts half above and half below instead of all of it under the letters.
  auto ink = metrics.ascent + metrics.descent;
  cell_.baseline = (cell_.height - ink) / 2 + metrics.ascent;

  auto width = configuration.pixelWidth();
  auto height = configuration.pixelHeight();
  if (!cellWidth() || !cellHeight()) {
    desktop::base::logError("The font face has an empty cell size.");
    return false;
  }

  auto barWidth =
      window::pixelsFor(static_cast<uint32_t>(ui::ScrollBar::kWidth), configuration.scale);
  auto textWidth = width > barWidth ? width - barWidth : 0;
  auto columns = textWidth / cellWidth();
  auto rows = height / cellHeight();

  if (!columns || !rows) {
    desktop::base::logError("A %ux%u window cannot hold a %ux%u character cell.", width, height,
                            cellWidth(), cellHeight());
    return false;
  }

  surface_.reset();
  image_.resize(static_cast<size_t>(width) * height);
  surface_ = drawing::wrapRaster({image_.data(), width, height, width * 4});
  if (!surface_) {
    return false;
  }
  refit(columns, rows);
  pixels_ = reinterpret_cast<uint8_t *>(image_.data());
  imageGeneration_ = configuration.generation;
  width_ = width;
  textWidth_ = textWidth;
  height_ = height;
  stride_ = width * sizeof(uint32_t);
  painted_.assign(static_cast<size_t>(columns_) * rows_, Painted{});
  paintedTables_.assign(rows_, PaintedTable{});
  dirtyRows_.assign(rows_, false);
  committed_.clear();
  ++layouts_;

  // Not in the new image.
  cursorShown_ = false;

  // Layout changes end any press or drag measured against the previous scrollbar geometry, and
  // any selection, whose rows may have changed. A link's tip is placed by the cell size.
  cancelPointer();
  hovered_ = 0;
  removeOverlay(linkTarget_);
  pointedMark_ = 0;
  over_.clear();
  followed_.clear();
  pinned_ = {};
  removeOverlay(pinnedRow_);
  // Lines may have moved, so what was found is searched for again, and the panel placed anew.
  findFrom_ = needle_.empty() ? kNoLine : oldestLine();
  removeOverlay(panel_);
  anchored_ = false;
  start_ = end_ = {};
  selectionText_.clear();
  selectionTouched_ = false;
  // A new image holds nothing yet, so every row and the gutter are painted at the next flush.
  repaint();
  // Tables are drawn at the window's scale, within its width.
  style_.faces.reset();
  layoutTables();
  return true;
}

bool Screen::openFonts(const desktop::ui::Font &font, bool fallback) {
  auto family = fallback ? desktop::ui::installedFamily(font, desktop::ui::Appearance{}.monospace)
                         : font.family;
  if (!drawing::installedFonts()->matchFamily(family.c_str())->count()) {
    return false;
  }
  text_.reset();
  boldText_.reset();
  family_ = std::move(family);
  boldBase_ = font.bold;
  return true;
}

bool Screen::attach(desktop::window::Window &window, const desktop::ui::Font &font) {
  window_ = &window;
  fontSize_ = font.size;
  if (!openFonts(font, true)) {
    desktop::base::logError("The terminal font %s is not installed.", font.family.c_str());
    return false;
  }
  return resize();
}

bool Screen::restyle(const desktop::ui::Font &font) {
  if ((font.family != family_ || font.bold != boldBase_) && !openFonts(font, false)) {
    desktop::base::logError("The font %s is not installed; keeping %s", font.family.c_str(),
                            family_.c_str());
  }
  fontSize_ = font.size;
  return resize();
}

} // namespace desktop::terminal

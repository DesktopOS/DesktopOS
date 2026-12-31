/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Terminal's text at another size
 *   Desktop Core Program
 **********************************************************/
#include "screen.h"
#include <algorithm>
#include <utility>

// What a change of size makes of the rows on the screen and in its scrollback. See
// services/terminal.md#reflow.
namespace desktop::terminal {

void Screen::refit(uint32_t columns, uint32_t rows) {
  if (columns == columns_ && rows == rows_) {
    return;
  }
  // The first size, with nothing on the screen yet, is cropped to as well.
  if (primary_ || !rows_) {
    crop(columns, rows);
  } else {
    reflow(columns, rows);
  }
  marginTop_ = 0;
  marginBottom_ = rows_;
}

void Screen::crop(uint32_t columns, uint32_t rows) {
  auto carried = std::min(rows, rows_);
  auto across = std::min(columns, columns_);
  auto first = carried && y_ >= carried ? y_ - carried + 1 : 0;

  std::vector<Cell> kept(static_cast<size_t>(columns) * rows, blankCell());
  std::vector<bool> keptWrapped(rows, false);
  for (uint32_t row = 0; row < carried; ++row) {
    for (uint32_t column = 0; column < across; ++column) {
      kept[static_cast<size_t>(row) * columns + column] = cellAt(column, first + row);
      kept[static_cast<size_t>(row) * columns + column].spare = false;
    }
    keptWrapped[row] = columns == columns_ && wrapped_[first + row];
  }
  cells_ = std::move(kept);
  wrapped_ = std::move(keptWrapped);
  columns_ = columns;
  rows_ = rows;

  // Commands marked on rows that moved or went are no longer where they were.
  if (first) {
    commands_.clear();
    jumped_.reset();
  }
  dropCommands({endLine(), 0}, {UINT64_MAX, 0});

  auto settle = [&](uint32_t &x, uint32_t &y) {
    x = std::min(x, columns_ - 1);
    y = std::min(y - std::min(y, first), rows_ - 1);
  };
  settle(x_, y_);
  settle(saved_.x, saved_.y);
  pending_ = false;
}

std::deque<Screen::Line> Screen::wrap(std::deque<Line> lines, uint64_t first, uint32_t columns,
                                      uint64_t kept, Point cursor,
                                      const std::vector<Point *> &places) const {
  std::deque<Line> result;
  auto place = places.begin();
  // Moves the places left on a line, those past its column `from` staying as far past `to`.
  auto settle = [&](uint64_t line, uint32_t from, uint32_t to) {
    for (; place != places.end() && (*place)->line <= line; ++place) {
      auto &at = **place;
      auto past = at.line == line && at.column > from ? at.column - from : 0;
      at = {first + result.size(), std::min(to + past, columns)};
    }
  };
  auto stays = [&](uint64_t line) { return line >= kept || blockAt(line); };
  auto blank = [](const Cell &cell) {
    return cell.character == U' ' && !cell.marks && !cell.link && !cell.wide && !cell.tail &&
           !cell.spare;
  };

  for (size_t index = 0; index < lines.size(); ++index) {
    auto number = first + index;
    if (stays(number)) {
      auto &row = lines[index];
      if (row.cells.size() > columns) {
        row.cells.resize(columns);
        if (row.cells.back().wide) {
          row.cells.back() = {.background = row.cells.back().background};
        }
      } else if (!row.cells.empty()) {
        row.cells.back().spare = false;
      }
      row.wrapped = false;
      settle(number, 0, 0);
      result.push_back(std::move(row));
      continue;
    }

    // The rows one line of text is on.
    auto last = index;
    while (lines[last].wrapped && last + 1 < lines.size() && !stays(first + last + 1)) {
      ++last;
    }
    // Its text ends before the blanks its last row ends with. Where those reached the edge in a
    // color of their own they are the row's background, which the last row has at any width.
    const auto &ending = lines[last].cells;
    Cell background;
    if (ending.size() == columns_ && blank(ending.back())) {
      background = ending.back();
    }
    auto length = static_cast<uint32_t>(ending.size());
    while (length && ending[length - 1] == background) {
      --length;
    }
    // What is before the cursor counts as text, since a space typed there is no different.
    if (cursor.line == first + last) {
      length = std::max(length, std::min(cursor.column, static_cast<uint32_t>(ending.size())));
    }

    // Most lines fit at either width.
    if (index == last && length <= columns && background == Cell{}) {
      auto &row = lines[index];
      row.cells.resize(std::min<size_t>(row.cells.size(), columns));
      row.wrapped = false;
      settle(number, 0, 0);
      result.push_back(std::move(row));
      continue;
    }

    Line row;
    for (; index <= last; ++index) {
      const auto &cells = lines[index].cells;
      auto count = index == last ? length : static_cast<uint32_t>(cells.size());
      for (uint32_t column = 0; column < count; ++column) {
        const auto &cell = cells[column];
        if (cell.tail || cell.spare) {
          continue;
        }
        auto taken = cell.wide && columns > 1 ? 2u : 1u;
        if (row.cells.size() + taken > columns) {
          if (row.cells.size() < columns) {
            row.cells.push_back({.background = cell.background, .spare = true});
          }
          row.wrapped = true;
          result.push_back(std::exchange(row, {}));
        }
        if (row.cells.empty()) {
          row.cells.reserve(columns);
        }
        Point here{first + index, column};
        for (; place != places.end() && **place <= here; ++place) {
          **place = {first + result.size(), static_cast<uint32_t>(row.cells.size())};
        }
        row.cells.push_back(cell);
        if (taken == 2) {
          auto tail = cell;
          tail.character = U' ';
          tail.marks = 0;
          tail.wide = false;
          tail.tail = true;
          row.cells.push_back(tail);
        }
      }
    }
    index = last;
    settle(first + last, length, static_cast<uint32_t>(row.cells.size()));
    if (background != Cell{}) {
      row.cells.resize(columns, background);
    }
    result.push_back(std::move(row));
  }

  // Places below what is written stay as far below it.
  for (; place != places.end(); ++place) {
    auto &at = **place;
    at = {at.line - lines.size() + result.size(), std::min(at.column, columns)};
  }
  return result;
}

void Screen::reflow(uint32_t columns, uint32_t rows) {
  const auto oldest = oldestLine();

  // The rows of the screen in use: down to the last with anything on it, the cursor included.
  auto used = y_ + 1;
  for (auto row = rows_; row > used; --row) {
    auto from = cells_.begin() + static_cast<ptrdiff_t>(row - 1) * columns_;
    if (std::any_of(from, from + columns_, [](const Cell &cell) { return cell != Cell{}; }) ||
        blockAt(retired_ + row - 1)) {
      used = row;
    }
  }
  auto lines = std::move(history_);
  for (uint32_t row = 0; row < used; ++row) {
    auto from = cells_.begin() + static_cast<ptrdiff_t>(row) * columns_;
    lines.push_back({{from, from + columns_}, wrapped_[row]});
  }

  // A prompt a shell waits at stays on the rows it is on, cut or not. The shell writes it again
  // when told of the new size, beginning as many rows above the cursor as it last wrote.
  constexpr auto kNone = UINT64_MAX;
  const auto prompt =
      !commands_.empty() && !commands_.back().output ? commands_.back().prompt.line : kNone;

  Point start{std::max(cleared_, oldest), 0}, view{retired_ - viewOffset_, 0};
  Point cursor{retired_ + y_, pending_ ? columns_ : x_}, saved{retired_ + saved_.y, saved_.x};
  const auto rewrapped = columns != columns_;
  const auto cut = rewrapped && (cursor.line >= prompt || blockAt(cursor.line));
  if (rewrapped) {
    std::vector<Point *> places{&start, &view, &cursor, &saved};
    size_t jumped = commands_.size();
    for (size_t index = 0; index < commands_.size(); ++index) {
      auto &command = commands_[index];
      if (jumped_ && command.prompt.line == *jumped_) {
        jumped = index;
      }
      places.push_back(&command.prompt);
      places.push_back(&command.input);
      if (command.output) {
        places.push_back(&*command.output);
      }
      if (command.end) {
        places.push_back(&*command.end);
      }
    }
    std::vector<Point> tables;
    for (const auto &block : blocks_) {
      tables.push_back({block.first, 0});
    }
    for (auto &table : tables) {
      places.push_back(&table);
    }
    if (currentMatch_) {
      places.push_back(&*currentMatch_);
    }
    // A table partly expired begins before the oldest line, by as much as it did.
    std::erase_if(places, [&](const Point *place) { return place->line < oldest; });
    std::ranges::stable_sort(places, {}, [](const Point *place) { return *place; });

    lines = wrap(std::move(lines), oldest, columns, prompt, cursor, places);
    for (size_t index = 0; index < tables.size(); ++index) {
      blocks_[index].first = tables[index].line;
    }
    if (jumped < commands_.size()) {
      jumped_ = commands_[jumped].prompt.line;
    }
  }

  // The screen shows as many of the last rows in use as it has room for, taking them back from the
  // scrollback, but none from before it was last cleared. The cursor is on it whatever else is.
  const auto end = oldest + lines.size();
  cleared_ = start.line;
  auto first = std::max(cleared_, end - std::min<uint64_t>(rows, end - oldest));
  first = std::min(first, cursor.line);

  cells_.assign(static_cast<size_t>(columns) * rows, Cell{});
  wrapped_.assign(rows, false);
  for (uint32_t row = 0; row < rows && first + row < end; ++row) {
    const auto &line = lines[static_cast<size_t>(first - oldest) + row];
    std::copy_n(line.cells.begin(), std::min<size_t>(line.cells.size(), columns),
                cells_.begin() + static_cast<ptrdiff_t>(row) * columns);
    wrapped_[row] = line.wrapped && row + 1 < rows;
  }
  lines.erase(lines.begin() + static_cast<ptrdiff_t>(first - oldest), lines.end());
  history_ = std::move(lines);
  while (history_.size() > scrollback_) {
    history_.pop_front();
  }
  retired_ = first;
  columns_ = columns;
  rows_ = rows;

  if (viewOffset_) {
    viewOffset_ =
        view.line < retired_
            ? static_cast<uint32_t>(std::min<uint64_t>(retired_ - view.line, history_.size()))
            : 0;
  }
  // At the end of a full row, the next character begins the row after.
  pending_ = mode(Mode::kWrap) && cursor.column == columns_ && !cut;
  x_ = std::min(cursor.column, columns_ - 1);
  y_ = static_cast<uint32_t>(cursor.line - retired_);
  saved_.x = std::min(saved.column, columns_ - 1);
  saved_.y = static_cast<uint32_t>(
      std::min<uint64_t>(saved.line - std::min(saved.line, retired_), rows_ - 1));

  // What was on rows past either end went with them.
  dropCommands({endLine(), 0}, {UINT64_MAX, 0});
  expireCommands();
  while (!blocks_.empty() && blocks_.back().end() > endLine()) {
    auto &block = blocks_.back();
    if (block.first < endLine()) {
      block.shown = static_cast<uint32_t>(endLine() - block.first);
    } else {
      blocks_.pop_back();
    }
  }
  expireTables();
}

} // namespace desktop::terminal

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   tui: cells of text
 *   Desktop Automation Utility
 **********************************************************/
#include "canvas.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <text/utf8.h>
#include <text/width.h>

namespace desktop::tui {
namespace {

// The next character of `text`: its bytes, the space that stands for one that does not print, and
// the columns it takes.
struct Character {
  std::string_view bytes;
  int columns = 0;
};
Character next(std::string_view text, size_t &offset) {
  auto start = offset;
  char32_t malformed = 0;
  auto character = text::next(text, offset, &malformed);
  auto columns = text::columns(character);
  if (columns < 0) {
    return {" ", 1};
  }
  if (malformed) {
    return {"\xef\xbf\xbd", 1};
  }
  return {text.substr(start, offset - start), columns};
}
} // namespace

int columnsOf(std::string_view text) {
  int columns = 0;
  for (size_t offset = 0; offset < text.size();) {
    columns += next(text, offset).columns;
  }
  return columns;
}

int columnsOf(const std::vector<Span> &line) {
  int columns = 0;
  for (const auto &span : line) {
    columns += columnsOf(span.text);
  }
  return columns;
}

std::vector<std::string> wrapped(std::string_view text, int width) {
  width = std::max(1, width);
  std::vector<std::string> lines;
  std::string line;
  int used = 0;
  auto finish = [&] {
    while (line.ends_with(' ')) {
      line.pop_back();
    }
    lines.push_back(std::move(line));
    line.clear();
    used = 0;
  };
  for (size_t at = 0; at <= text.size();) {
    // A word with the spaces before it, up to the next space or line break.
    auto word = at;
    while (word < text.size() && text[word] == ' ') {
      ++word;
    }
    auto end = std::min(text.find_first_of(" \n", word), text.size());
    auto spaces = static_cast<int>(word - at);
    auto letters = text.substr(word, end - word);
    auto columns = columnsOf(letters);
    if (used > 0 && used + spaces + columns > width) {
      finish();
      spaces = 0;
    }
    line.append(static_cast<size_t>(std::min(spaces, width - used)), ' ');
    used = std::min(width, used + spaces);
    for (size_t offset = 0; offset < letters.size();) {
      auto character = next(letters, offset);
      if (used > 0 && used + character.columns > width) {
        finish();
      }
      line += character.bytes;
      used += character.columns;
    }
    if (end >= text.size()) {
      break;
    }
    at = end;
    if (text[end] == '\n') {
      finish();
      ++at;
    }
  }
  finish();
  return lines;
}

Canvas::Canvas(int width, int height)
    : width_(std::max(0, width)),
      rows_(static_cast<size_t>(std::max(0, height)),
            std::vector<Cell>(static_cast<size_t>(std::max(0, width)))) {}

Canvas::Cell *Canvas::at(int row, int column) {
  if (row < 0 || row >= height() || column < 0 || column >= width_) {
    return nullptr;
  }
  return &rows_[static_cast<size_t>(row)][static_cast<size_t>(column)];
}

// Blanks a cell about to be written over, and the other half of the wide character it is half of.
void Canvas::clear(int row, int column) {
  auto *cell = at(row, column);
  if (!cell) {
    return;
  }
  if (cell->text.empty()) {
    if (auto *lead = at(row, column - 1)) {
      lead->text = " ";
    }
  }
  if (auto *after = at(row, column + 1); after && after->text.empty()) {
    after->text = " ";
  }
  cell->text = " ";
}

void Canvas::put(int row, int column, std::string_view text, const Style &style, int limit) {
  auto cut = columnsOf(text) > limit;
  auto room = cut ? limit - 1 : limit;
  int used = 0;
  Cell *last = nullptr;
  for (size_t offset = 0; offset < text.size();) {
    auto character = next(text, offset);
    if (character.columns == 0) {
      if (last) {
        last->text += character.bytes;
      }
      continue;
    }
    if (used + character.columns > room) {
      break;
    }
    // A wide character with a half outside is left out.
    last = at(row, column + used + character.columns - 1) ? at(row, column + used) : nullptr;
    if (last) {
      for (int half = 0; half < character.columns; ++half) {
        clear(row, column + used + half);
        at(row, column + used + half)->style = style;
      }
      last->text = character.bytes;
      if (character.columns == 2) {
        at(row, column + used + 1)->text.clear();
      }
    }
    used += character.columns;
  }
  if (cut && limit > 0) {
    if (auto *cell = at(row, column + used)) {
      clear(row, column + used);
      cell->text = "…";
      cell->style = style;
    }
  }
}

void Canvas::put(int row, int column, const std::vector<Span> &line, int limit) {
  for (const auto &span : line) {
    put(row, column, span.text, span.style, limit);
    auto columns = columnsOf(span.text);
    if (columns > limit) {
      return;
    }
    column += columns;
    limit -= columns;
  }
}

void Canvas::draw(int row, int column, const description::Pixels &pixels) {
  auto wide = size_t{pixels.image.width}, tall = size_t{pixels.image.height};
  if (pixels.bytes.size() < wide * tall * 3) {
    return;
  }
  auto pixel = [&](size_t x, size_t y) {
    const auto *at = &pixels.bytes[(y * wide + x) * 3];
    return uint32_t{at[0]} << 16 | uint32_t{at[1]} << 8 | at[2];
  };
  // The upper half of a cell in one color over a cell filled with the other.
  for (size_t y = 0; y < tall; y += 2) {
    for (size_t x = 0; x < wide; ++x) {
      Style style{.ink = pixel(x, y)};
      if (y + 1 < tall) {
        style.color = pixel(x, y + 1);
      }
      put(row + static_cast<int>(y / 2), column + static_cast<int>(x), "▀", style, 1);
    }
  }
}

void Canvas::style(int row, int column, int width, const Style &style) {
  for (int each = column; each < column + width; ++each) {
    if (auto *cell = at(row, each)) {
      cell->style = style;
    }
  }
}

void Canvas::paint(const Canvas &from, int first, int rows, int row, int column) {
  for (int each = 0; each < rows; ++each) {
    if (first + each < 0 || first + each >= from.height()) {
      continue;
    }
    const auto &source = from.rows_[static_cast<size_t>(first + each)];
    clear(row + each, column);
    clear(row + each, column + from.width_ - 1);
    for (int index = 0; index < from.width_; ++index) {
      if (auto *cell = at(row + each, column + index)) {
        *cell = source[static_cast<size_t>(index)];
      }
    }
  }
}

std::string Canvas::text(int row) const {
  std::string line;
  if (row < 0 || row >= height()) {
    return line;
  }
  // From the end, so a field's blanks past its text are told from the spaces in it.
  const auto &cells = rows_[static_cast<size_t>(row)];
  std::vector<std::string_view> parts(cells.size());
  bool past = true;
  for (size_t index = cells.size(); index-- > 0;) {
    const auto &cell = cells[index];
    past = !cell.style.field || (past && cell.text == " ") ||
           (index + 1 < cells.size() && !cells[index + 1].style.field && cell.text == " ");
    parts[index] = cell.style.field && past ? std::string_view("_") : std::string_view(cell.text);
  }
  for (auto part : parts) {
    line += part;
  }
  while (line.ends_with(' ')) {
    line.pop_back();
  }
  return line;
}

std::string Canvas::drawn(int row) const {
  std::string line;
  if (row < 0 || row >= height()) {
    return line;
  }
  Style now;
  for (const auto &cell : rows_[static_cast<size_t>(row)]) {
    if (cell.style != now) {
      now = cell.style;
      line += "\033[0";
      line += now.bold ? ";1" : "";
      line += now.underline || now.field ? ";4" : "";
      line += now.reverse ? ";7" : "";
      line += now.faint ? ";90" : "";
      auto colored = [&](const char *which, const std::optional<uint32_t> &color) {
        if (color) {
          char code[32];
          std::snprintf(code, sizeof code, ";%s;2;%u;%u;%u", which, (*color >> 16) & 0xff,
                        (*color >> 8) & 0xff, *color & 0xff);
          line += code;
        }
      };
      colored("48", now.color);
      colored("38", now.ink);
      line += "m";
    }
    line += cell.text;
  }
  if (now != Style{}) {
    line += "\033[0m";
  }
  return line;
}
} // namespace desktop::tui

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   tui: cells of text
 *   Desktop Automation Utility
 **********************************************************/
#pragma once
#include <cstdint>
#include <description/node.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::tui {

// How a cell is drawn. `field` is the underline of what takes text, which a row's plain text says
// with underscores; `faint` is the terminal's gray, for what cannot be used and what a key does;
// and `color` fills the cell with one of its own, 0xRRGGBB, and `ink` draws its character in one.
struct Style {
  bool bold = false;
  bool underline = false;
  bool field = false;
  bool reverse = false;
  bool faint = false;
  std::optional<uint32_t> color = std::nullopt;
  std::optional<uint32_t> ink = std::nullopt;
  bool operator==(const Style &) const = default;
};

// Some of a line's text, in one style.
struct Span {
  std::string text;
  Style style = {};
};

// The columns text takes, and the lines it breaks into at spaces to fit `width`, a longer word cut
// where it must be. What does not print counts as the space it is drawn as.
int columnsOf(std::string_view text);
int columnsOf(const std::vector<Span> &line);
std::vector<std::string> wrapped(std::string_view text, int width);

// A rectangle of cells, each a character with what combines with it.
class Canvas {
public:
  Canvas() = default;
  Canvas(int width, int height);

  int width() const { return width_; }
  int height() const { return static_cast<int>(rows_.size()); }

  // Writes text from a cell on, in at most `limit` columns, ending in an ellipsis where it is cut.
  // A character that does not print, as an escape is, becomes a space, so nothing a window says of
  // itself reaches the terminal as anything but text. What is outside the canvas is left out.
  void put(int row, int column, std::string_view text, const Style &style, int limit);
  void put(int row, int column, const std::vector<Span> &line, int limit);

  // Draws a picture with its top left corner at a cell, a pixel to a column and two to a row.
  void draw(int row, int column, const description::Pixels &pixels);

  // Restyles cells, keeping their text.
  void style(int row, int column, int width, const Style &style);

  // Copies `rows` rows of another canvas, from `first` on, with their top left corner at a cell.
  void paint(const Canvas &from, int first, int rows, int row, int column);

  // A row as plain text, without the blanks at its end, and as what draws it on a terminal, whole
  // and ending in the plain style.
  std::string text(int row) const;
  std::string drawn(int row) const;

private:
  // `text` is empty in the second cell of a wide character.
  struct Cell {
    std::string text = " ";
    Style style;
  };
  Cell *at(int row, int column);
  void clear(int row, int column);

  int width_ = 0;
  std::vector<std::vector<Cell>> rows_;
};
} // namespace desktop::tui

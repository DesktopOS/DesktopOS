/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   show: a window laid out in cells
 *   Desktop Automation Utility
 **********************************************************/
#pragma once
#include "canvas.h"

#include <description/node.h>
#include <map>
#include <optional>
#include <string>
#include <vector>

// Lays a window's controls out as text, by what the window says of them alone: where each is beside
// the others, and what it holds. See apps/show/README.md#how-a-window-is-laid-out.
namespace desktop::show {

// Whether a person can do something with a control, so the keyboard stops at it.
bool usable(const description::Node &node);

// Whether a control is a field of more than one line.
bool multiline(const description::Node &node);

// The number of a table's selected row, or none.
std::optional<int> selectedRow(const description::Node &table);

// What is being typed into the field with the keyboard, and where the caret is in it, in bytes.
struct Typing {
  std::string text;
  size_t caret = 0;
  bool secret = false;
};

// Where a control a person can use is. One in a scroll region is where it would be if the region
// showed all it holds, with `region` naming the region, and `shown` says whether it is in view.
struct Place {
  std::string path;
  std::string region;
  int row = 0, column = 0, width = 0, height = 0;
  bool shown = true;
};

// What the program adds to what a window says: which control has the keyboard, what is typed there,
// and how far each table and scroll region, by its path, is scrolled. The window as a whole, an
// empty path, scrolls where it is taller than the screen.
struct Look {
  std::string focus;
  std::optional<Typing> typing;
  std::map<std::string, int> scrolled;
};

struct Laid {
  Canvas canvas;

  // The controls a person can use, in the order Tab goes through them.
  std::vector<Place> places;

  // Look::scrolled, moved so what has the keyboard, and the row a table has selected, are in view.
  std::map<std::string, int> scrolled;

  // How many rows of each table are in view.
  std::map<std::string, int> rows;

  // Where the caret is while typing.
  std::optional<std::pair<int, int>> caret;
};

// Lays a window out in `width` columns and `height` rows, or without a height in as many rows as it
// takes, with everything its scroll regions hold.
Laid lay(const description::Node &root, int width, std::optional<int> height, const Look &look);
} // namespace desktop::show

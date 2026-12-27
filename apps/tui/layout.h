/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   tui: a window laid out in cells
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
// the others, and what it holds. See apps/tui/README.md#how-a-window-is-laid-out.
namespace desktop::tui {

// Whether a person can do something with a control, so the keyboard stops at it.
bool usable(const description::Node &node);

// Whether a control shows text of many lines, as an editor does.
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

// Something a control shows that is asked for apart from it: some of an editor's lines, or without
// a `count`, the picture it shows, by its identity, to fit a size in pixels.
struct Want {
  std::string path;
  uint64_t first = 0, count = 0;
  uint64_t identity = 0;
  uint32_t width = 0, height = 0;
  bool operator==(const Want &) const = default;
};

// A picture as it was given for a Want.
struct Given {
  Want want;
  description::Pixels pixels;
};

// What the program adds to what a window says: which control has the keyboard, what is typed there,
// which of a table's columns is being chosen to sort by, and how far each table, text and scroll
// region, by its path, is scrolled, a text by lines. The window as a whole, an empty path, scrolls
// where it is taller than the screen. With `pictures` they are drawn, those given by their
// controls' paths, and otherwise only named.
struct Look {
  std::string focus;
  std::optional<Typing> typing;
  std::optional<size_t> column = std::nullopt;
  std::map<std::string, int> scrolled;
  bool pictures = false;
  std::map<std::string, Given> given = {};
};

struct Laid {
  Canvas canvas;

  // The controls a person can use, in the order Tab goes through them.
  std::vector<Place> places;

  // Look::scrolled, moved so what has the keyboard, and the row a table has selected, are in view.
  std::map<std::string, int> scrolled;

  // How many rows of each table and text are in view.
  std::map<std::string, int> rows;

  // Where the caret is while typing.
  std::optional<std::pair<int, int>> caret;

  // What has to be asked for to draw it all.
  std::vector<Want> wants;
};

// Lays a window out in `width` columns and `height` rows, or without a height in as many rows as it
// takes, with everything its scroll regions hold.
Laid lay(const description::Node &root, int width, std::optional<int> height, const Look &look);
} // namespace desktop::tui

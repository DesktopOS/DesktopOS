/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   tui: a window at the keyboard
 *   Desktop Automation Utility
 **********************************************************/
#pragma once
#include "canvas.h"
#include "keys.h"
#include "layout.h"

#include <cstddef>
#include <cstdint>
#include <description/node.h>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace desktop::tui {

// What a key asks of the window: an action, some number of times, or without one a value.
struct Request {
  std::string path;
  std::optional<description::Action> action;
  int times = 1;
  std::string value;
  bool operator==(const Request &) const = default;
};

// A window's controls on a terminal's screen, with a keyboard of their own: which control has it,
// what is being typed and what list is open are kept here, and the window hears only what is asked
// of its controls. See apps/tui/README.md#keys.
class View {
public:
  // Shows a window's controls as they are now, each table with the rows `wanted` says. What has the
  // keyboard keeps it while it is still there.
  void show(description::Node tree);

  // What the keys that go out of a window do, which the first line says: whether `q` ends the
  // program rather than going back to the list of windows.
  struct Ways {
    bool quits = false;
  };

  // Shows another window: nothing of the one before is kept.
  void open(std::string title, Ways ways);

  // The rows of a table to read for it to be drawn on a screen `height` rows tall.
  struct Rows {
    uint64_t first = 0, count = 0;
  };
  Rows wanted(const description::Node &table, int height) const;

  // Takes a key, and gives what it asks of the window, in order.
  std::vector<Request> press(const Key &key);

  // Whether a key asked to leave the window, or the program.
  enum class Leaving : uint8_t { No, Window, Program };
  Leaving leaving() const { return leaving_; }

  // Says something on the last line, until the next key.
  void say(std::string message) { message_ = std::move(message); }

  struct Screen {
    Canvas canvas;
    std::optional<std::pair<int, int>> caret;
  };
  Screen draw(int width, int height);

  const std::string &focus() const { return focus_; }

private:
  // A combo box's list, open over the controls.
  struct List {
    size_t chosen = 0;
  };

  const description::Node *focused() const;
  const Place *place() const;
  void refocus();
  void step(int by);
  bool move(Key::Kind direction);
  void type(const description::Node &node, std::string text);
  std::vector<Request> activate(const description::Node &node);
  std::vector<Request> pressTyping(const Key &key);
  std::vector<Request> pressList(const Key &key);
  void drawList(Canvas &canvas, int top, int bottom) const;
  std::string hint() const;
  std::string keys() const;

  std::string title_;
  Ways ways_;
  description::Node tree_;
  Look look_;
  std::vector<Place> places_;
  std::map<std::string, int> rows_;
  std::string focus_;
  size_t index_ = 0; // Of the control with the keyboard among `places_`.
  std::optional<List> list_;
  std::string message_;
  Leaving leaving_ = Leaving::No;
};
} // namespace desktop::tui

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

// What a key asks of the window: an action of a control's, some number of times; a value for it; an
// order for a table; or closing what is open, which names no control. The last three are for the
// window on the screen, or the one a row of the list is for: hiding it or bringing it back, going
// to it, and closing it.
struct Request {
  enum class Kind : uint8_t { Execute, Set, Sort, Dismiss, Hide, Visit, Close };
  Kind kind = Kind::Execute;
  std::string path = {};
  description::Action action = description::Action::Activate;
  int times = 1;
  std::string value = {};
  description::Order order = {};
  bool operator==(const Request &) const = default;
};

// A key, and what it does as an imperative: `q` and `Quit`.
struct Shortcut {
  std::string key, does;
};

// A window's controls on a terminal's screen, with a keyboard of their own: which control has it,
// what is being typed and what list is open are kept here, and the window hears only what is asked
// of its controls. See apps/tui/README.md#keys.
class View {
public:
  // Shows a window's controls as they are now, each table and text with the rows `wanted` says.
  // What has the keyboard keeps it while it is still there.
  void show(description::Node tree);

  // What the keys that go out of a window do, which the first line says: whether `q` ends the
  // program rather than going back to the list of windows, and whether Escape closes something, as
  // it does a dialog.
  struct Ways {
    bool quits = false;
    bool closes = false;
  };

  // Shows another window: nothing of the one before is kept.
  void open(std::string title, Ways ways);

  // The window shown took another title.
  void rename(std::string title) { title_ = std::move(title); }

  // Whether keys are for something begun in the window, such as text being typed.
  bool busy() const { return list_ || look_.typing || look_.column; }

  // Something opened over the window shown, or closed, that Escape closes.
  void closes(bool closes) { ways_.closes = closes; }

  // The windows there are keys for: the control the keyboard is on for them to be for it, or any
  // where that is empty, and whether it is hidden.
  struct Real {
    std::string on;
    bool hidden = false;
  };
  void has(std::vector<Real> real) { real_ = std::move(real); }

  // The rows of a table, or lines of a text, to read for it to be drawn on a screen `height` rows
  // tall.
  struct Rows {
    uint64_t first = 0, count = 0;
  };
  Rows wanted(const description::Node &node, int height) const;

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

  // What the last drawing lacked, if there is anything that has not been answered since the window
  // was last shown, and the answers to it, which the next drawing shows. One with nothing in it
  // leaves what was drawn.
  std::optional<Want> want() const;
  void give(const Want &want, description::Lines lines);
  void give(const Want &want, description::Pixels pixels);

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
  std::vector<Request> pressHeader(const Key &key);
  std::vector<Request> pressOutline(const description::Node &node, bool right) const;
  void drawList(Canvas &canvas, int top, int bottom) const;
  std::vector<Span> hint() const;
  const Real *real() const;
  std::vector<Shortcut> keys() const;

  std::string title_;
  Ways ways_;
  std::vector<Real> real_;
  description::Node tree_;
  Look look_;
  std::vector<Place> places_;
  std::map<std::string, int> rows_;
  std::vector<Want> wants_, answered_;
  std::string focus_;
  size_t index_ = 0; // Of the control with the keyboard among `places_`.
  std::optional<List> list_;
  std::string message_;
  Leaving leaving_ = Leaving::No;
};
} // namespace desktop::tui

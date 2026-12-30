/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The emoji picker's surface
 *   Desktop Shell
 **********************************************************/
#pragma once
#include "emoji.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <ui/controls.h>
#include <ui/input.h>
#include <window/window.h>

// What the emoji picker's surface shows and does: a search field, the groups, the emoji in a grid
// that scrolls, and the name of the one selected. See emoji.md.
namespace desktop::shell::emoji {

// Draws emoji at any size, opening the font the first time. Shared by the cells of a grid.
class Glyphs;

class Panel {
public:
  struct Hooks {
    // Build the view again.
    std::function<void()> invalidate;
    // Close the surface.
    std::function<void()> close;
    // Type an emoji into the window the surface opened over, which it may stay open for.
    std::function<void(std::string)> insert;
  };

  // `state` is the settings::state file the emoji used lately and the skin tone are kept in, read
  // the first time the panel is opened with /User present, before which nothing is written to it.
  Panel(std::string state, Hooks hooks);
  ~Panel();
  Panel(const Panel &) = delete;
  Panel &operator=(const Panel &) = delete;

  // As the surface opens: everything shown, with nothing typed. The first time reads the table.
  void open();

  // The surface's content, `granted` units tall, or of a height not yet known for zero: as much of
  // the grid as fits. width() and height() are the size to ask for.
  ui::Element content(float granted = 0);
  float width() const;
  float height() const;
  static constexpr float kPadding = 8;

  // The text's growth (Tree::textGrowth), which the field, headings and names add.
  void textGrowth(float growth) { growth_ = growth; }

  // The input it answers before its field sees it, for Popup::intercept. True if it took the event.
  bool accept(const window::Event &event);

private:
  // Types the emoji selected.
  void insert();
  void changed();
  // Shows a heading's emoji from the top, the first of them selected.
  void show(size_t heading);
  // Shows the group before or after the one the selection is in.
  void turn(int by);
  void nextTone();
  // Scrolls to `offset`, or as near as there is content for. Whether it moved.
  bool scrollTo(float offset);
  void reveal();
  float lineHeight(size_t line) const;
  // How far down the grid's content a line's top is, and the line at an offset into it.
  float topOf(size_t line) const;
  size_t lineAt(float offset) const;
  float room() const;
  float mostOffset() const;
  ui::Element groups();
  ui::Element grid();
  ui::Element footer();
  void load();
  void save();

  std::string state_;
  Hooks hooks_;
  std::optional<Picker> picker_;
  std::shared_ptr<Glyphs> glyphs_;
  ui::State<std::string> query_{""};
  // How far the grid is scrolled, in logical units, and whether the selection moved since it was
  // last brought into view.
  float offset_ = 0;
  bool reveal_ = false;
  // The place the pointer is over, whose name is shown until the selection moves.
  std::optional<size_t> pointed_;
  float granted_ = 0;
  float growth_ = 0;
  bool loaded_ = false;
  bool leftShift_ = false, rightShift_ = false;
  ui::ChordReader chords_;
  ui::Lifetime lifetime_;
};

} // namespace desktop::shell::emoji

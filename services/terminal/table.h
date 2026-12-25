/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A table a command wrote
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstdint>
#include <description/terminal.h>
#include <drawing/skia.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <ui/appearance.h>
#include <ui/fonts.h>
#include <ui/input.h>
#include <ui/paint.h>
#include <vector>
#include <window/window.h>

namespace desktop::terminal {

// What every table in a Terminal is drawn with, at its window's scale.
struct TableStyle {
  std::unique_ptr<ui::Faces> faces;
  uint64_t opened = 0; // How many times faces have been, which tells new ones from old.
  ui::Pictures pictures;
  ui::Colors colors;
};

// A table a command described, drawn among the Terminal's cells as the toolkit's own: a small tree
// of its controls, the table and beneath it the buttons of what can be done with a row. It sorts by
// the header pressed, long after the command ended. It has no keyboard, which stays the program's.
// The Screen keeps where it is and gives it its size. See services/terminal.md#tables.
class OutputTable {
public:
  // The style is the Screen's, which outlives it.
  OutputTable(description::Output output, const TableStyle &style);

  const description::Output &output() const { return output_; }

  // How many lines `cell` logical units high it takes: one for its header and for each row where
  // its text fits in one.
  uint32_t linesFor(float cell) const;

  // Lays it out in `height` logical units, all that its lines come to, `cell` of them to a line,
  // and at most `width` across. Again after the style changes.
  void layout(float width, float height, float cell);

  // How far across it is drawn, in logical units.
  float width() const { return width_; }

  // A pointer event, in its own logical units. Whether anything it draws changed.
  bool accept(const window::Event &event);

  // What a button or a second press on a row asked to be typed, once.
  struct Asked {
    description::Command command;
    std::string identity;
  };
  std::optional<Asked> takeAsked();

  // Whether what a button types would reach a shell's prompt, without which they are disabled.
  // Whether anything it draws changed.
  bool ready(bool ready);

  // Draws it with its top left corner at the canvas's origin.
  void paint(SkCanvas &canvas) const;

  // The rows in the order shown: how many, what one says, how far down its middle is, and choosing
  // one, as a press does.
  size_t rowCount() const { return order_.size(); }
  std::string textOf(size_t row) const;
  float middleOf(size_t row) const;
  void choose(size_t row);

  // Changes whenever what it draws or the order of its rows does.
  uint64_t revision() const { return revision_; }

private:
  // In logical units, before the text grows: the least a row holding a line of text takes, the
  // strip the buttons are in, the least a table with one is wide, and how long a column's meters
  // are.
  static constexpr float kRow = 16;
  static constexpr float kFooter = 30;
  static constexpr float kNarrowest = 240;
  static constexpr float kMeter = 72;

  const description::Table &table() const { return output_.table; }
  bool commanded() const { return !table().commands.empty(); }
  float growth() const { return style_.faces ? style_.faces->growth() : 0; }
  const description::Row *chosen() const;
  uint32_t footerLines(float cell) const;
  void measureColumns();
  std::vector<float> widthsWithin(float width) const;
  ui::Element view();
  void declare();
  void sort();
  void ask(size_t command);

  const TableStyle &style_;
  description::Output output_;

  // The rows shown, by their index in the output's, and the table's bindings.
  std::vector<size_t> order_;
  ui::State<std::optional<size_t>> selected_{std::nullopt};
  ui::State<ui::TableSort> sort_{{}};

  // Each column's width when nothing is cut, by the faces opened when they were measured.
  std::vector<float> natural_;
  uint64_t measured_ = 0;

  // How it was last laid out: as wide as its columns and buttons take, the height of its lines, of
  // the strip under the table and of each row, and its columns' widths.
  float width_ = 0, height_ = 0, footer_ = 0, row_ = 0;
  std::vector<float> widths_;

  bool ready_ = false;
  std::optional<Asked> asked_;
  uint64_t revision_ = 1;
  ui::Lifetime lifetime_;
  ui::Tree tree_;
  ui::Input input_;
};
} // namespace desktop::terminal

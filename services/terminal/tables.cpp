/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tables among a Terminal's text
 *   Desktop Core Program
 **********************************************************/
#include "keys.h"
#include "screen.h"
#include <algorithm>
#include <text/utf8.h>
#include <ui/fonts.h>

// Where the tables commands describe are on the screen, and how they are drawn, pressed and written
// over. What one is, its rows and its buttons, is an OutputTable's. See
// services/terminal.md#tables.
namespace desktop::terminal {

float Screen::unitsOf(uint32_t pixels) const {
  return static_cast<float>(pixels) * window::kUnitScale /
         static_cast<float>(window_->configuration().scale);
}

void Screen::describe(std::string_view piece) {
  if (auto output = described_.take(piece)) {
    place(std::move(*output));
  }
}

void Screen::place(description::Output output) {
  lift();
  pending_ = false;
  if (x_) {
    newline();
  }
  // Text where a program draws a screen of its own or keeps rows in place, which move under it.
  if (!tables_ || primary_ || marginTop_ || marginBottom_ != rows_ || !openTableStyle()) {
    for (size_t offset = 0; offset < output.text.size();) {
      auto character = desktop::text::next(output.text, offset);
      if (character == '\n') {
        newline();
      } else {
        put(character);
      }
    }
    return;
  }

  Block block{.serial = ++serials_, .first = retired_ + y_};
  block.table = std::make_unique<OutputTable>(std::move(output), style_);
  block.lines = block.shown = block.table->linesFor(unitsOf(cellHeight()));
  block.table->ready(prompted_);
  for (uint32_t line = 0; line < block.lines; ++line) {
    blankRows(y_, 1);
    newline();
  }
  block.table->layout(unitsOf(textWidth_), unitsOf(block.lines * cellHeight()),
                      unitsOf(cellHeight()));
  markTable(block);
  auto after = std::ranges::upper_bound(blocks_, block.first, {}, &Block::first);
  blocks_.insert(after, std::move(block));
  expireTables();
}

Screen::Block *Screen::blockAt(uint64_t line) {
  // Most lines asked about are after the last table.
  if (blocks_.empty() || line >= blocks_.back().end()) {
    return nullptr;
  }
  auto after = std::ranges::upper_bound(blocks_, line, {}, &Block::first);
  if (after == blocks_.begin()) {
    return nullptr;
  }
  auto &block = *std::prev(after);
  return line < block.end() ? &block : nullptr;
}

const Screen::Block *Screen::blockAt(uint64_t line) const {
  return const_cast<Screen *>(this)->blockAt(line);
}

Screen::Block *Screen::blockNamed(uint64_t serial) {
  auto found = std::ranges::find(blocks_, serial, &Block::serial);
  return serial && found != blocks_.end() ? &*found : nullptr;
}

Screen::Block *Screen::blockUnder(float x, float y) {
  auto down = y / unitsOf(cellHeight());
  if (x < 0 || down < 0 || down >= static_cast<float>(rows_)) {
    return nullptr;
  }
  auto *block = blockAt(retired_ - viewOffset_ + static_cast<uint64_t>(down));
  return block && x < block->table->width() ? block : nullptr;
}

uint64_t Screen::lineOf(const Block &block, size_t row) const {
  return block.first + static_cast<uint64_t>(block.table->middleOf(row) / unitsOf(cellHeight()));
}

std::optional<size_t> Screen::rowOn(const Block &block, uint64_t line) const {
  for (size_t row = 0; row < block.table->rowCount(); ++row) {
    if (lineOf(block, row) == line) {
      return row;
    }
  }
  return std::nullopt;
}

void Screen::cutTable(uint64_t line) {
  auto *block = blockAt(line);
  if (!block) {
    return;
  }
  markTable(*block);
  if (line == block->first) {
    blocks_.erase(blocks_.begin() + (block - &blocks_.front()));
  } else {
    block->shown = static_cast<uint32_t>(line - block->first);
  }
}

void Screen::cutTables(uint32_t first, uint32_t last) {
  for (auto row = first; row < last && !blocks_.empty(); ++row) {
    cutTable(retired_ + row);
  }
}

void Screen::expireTables() {
  while (!blocks_.empty() && blocks_.front().end() <= oldestLine()) {
    blocks_.pop_front();
  }
}

bool Screen::selected(const Block &block) const {
  return selecting() && start_ < Point{block.end(), 0} && end_ > Point{block.first, 0};
}

void Screen::setInterface(const ui::Font &font) {
  if (interface_.family == font.family && interface_.size == font.size) {
    return;
  }
  interface_ = font;
  if (style_.faces) {
    style_.faces.reset();
    layoutTables();
  }
}

bool Screen::openTableStyle() {
  if (style_.faces) {
    return true;
  }
  if (!style_.opened) {
    style_.pictures = ui::Pictures::installed();
  }
  style_.colors = colors_;
  style_.faces = ui::Faces::open(ui::installedFamily(interface_, ui::Appearance{}.ui),
                                 interface_.size, window_->configuration().scale, false);
  if (!style_.faces) {
    return false;
  }
  ++style_.opened;
  return true;
}

void Screen::layoutTables() {
  if (blocks_.empty() || !openTableStyle()) {
    return;
  }
  for (auto &block : blocks_) {
    block.table->layout(unitsOf(textWidth_), unitsOf(block.lines * cellHeight()),
                        unitsOf(cellHeight()));
    markTable(block);
  }
}

void Screen::markTable(const Block &block) {
  if (!needle_.empty()) {
    findFrom_ = std::min(findFrom_, std::max(block.first, oldestLine()));
  }
  if (selected(block)) {
    selectionTouched_ = true;
  }
  auto top = retired_ - viewOffset_;
  for (auto line = std::max(block.first, top); line < std::min(block.end(), top + rows_); ++line) {
    mark(static_cast<uint32_t>(line - top));
  }
}

void Screen::leaveTable() {
  heldTable_ = 0;
  if (auto *block = blockNamed(std::exchange(hoveredTable_, 0))) {
    window::Event left;
    left.kind = window::Input::kLeave;
    if (block->table->accept(left)) {
      markTable(*block);
    }
  }
}

bool Screen::pointerInTable(const window::Event &event, bool elsewhere) {
  auto *block = blockNamed(heldTable_);
  if (!block) {
    heldTable_ = 0;
    block = elsewhere ? nullptr : blockUnder(pointerX_, pointerY_);
  }
  if (hoveredTable_ && (!block || block->serial != hoveredTable_)) {
    leaveTable();
  }
  if (!block) {
    return false;
  }
  auto button = event.kind == window::Input::kButton;
  if (button && event.button != 1) {
    return true;
  }
  if (button) {
    heldTable_ = event.buttonAction == 1 ? block->serial : 0;
    if (heldTable_) {
      clearSelection();
      clicks_ = 0;
    }
  }
  hoveredTable_ = block->serial;

  // Its top may be above the view, by whole lines.
  auto lines = static_cast<float>(static_cast<int64_t>(block->first) -
                                  static_cast<int64_t>(retired_ - viewOffset_));
  auto inside = event;
  inside.y -= static_cast<int32_t>(std::lround(lines * unitsOf(cellHeight())));
  if (block->table->accept(inside)) {
    markTable(*block);
  }
  if (auto asked = block->table->takeAsked()) {
    auto what = asked->identity;
    if (asked->command.path) {
      // Where it was written, unless the shell is still there.
      const auto &directory = block->table->output().directory;
      if (!what.starts_with('/') && !directory.empty() && directory != directory_) {
        what = directory + (directory.ends_with('/') ? "" : "/") + what;
      } else if (what.starts_with('-')) {
        what = "./" + what;
      }
    }
    typed_ = asked->command.command + " " + shellQuoted(what);
  }
  return true;
}

std::string Screen::typedAtPrompt() const {
  if (!prompted_ || primary_ || commands_.empty()) {
    return {};
  }
  Point here{retired_ + y_, pending_ ? columns_ : x_};
  const auto &input = commands_.back().input;
  return input < here ? textOf(input, here) : std::string();
}

void Screen::paintTable(uint32_t row, const Block &block) {
  auto line = retired_ - viewOffset_ + row;
  auto found = std::ranges::lower_bound(matches_, Point{line, 0}, {}, &Match::start);
  PaintedTable wanted{block.serial, block.table->revision(),
                      static_cast<uint32_t>(line - block.first), selected(block),
                      found != matches_.end() && found->start.line == line};
  if (paintedTables_[row] == wanted) {
    return;
  }
  paintedTables_[row] = wanted;
  std::fill_n(painted_.begin() + static_cast<ptrdiff_t>(row) * columns_, columns_, Painted{});

  auto &canvas = *surface_->getCanvas();
  auto top = static_cast<float>(row * cellHeight());
  auto bottom = static_cast<float>(row + 1 == rows_ ? height_ : (row + 1) * cellHeight());
  auto area = SkRect::MakeLTRB(0, top, textWidth_, bottom);
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(area);
  canvas.clear(drawing::opaque(scheme_.background));
  {
    SkAutoCanvasRestore moved(&canvas, true);
    canvas.clipRect(SkRect::MakeXYWH(0, top, textWidth_, cellHeight()));
    canvas.translate(0, top - static_cast<float>(wanted.line * cellHeight()));
    block.table->paint(canvas);
  }
  if (wanted.selected || wanted.matched) {
    SkPaint tint;
    tint.setColor(drawing::opaque(wanted.selected ? colors_.selection : colors_.selectionRow));
    tint.setAlphaf(0.35f);
    canvas.drawRect(area, tint);
  }
  dirtyRows_[row] = true;
}
} // namespace desktop::terminal

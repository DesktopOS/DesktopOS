/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A table a command wrote
 *   Desktop Core Program
 **********************************************************/
#include "table.h"

#include <algorithm>
#include <cmath>
#include <description/description.h>
#include <numeric>
#include <ui/controls.h>
#include <utility>

namespace desktop::terminal {
namespace {
// What the toolkit's table puts around a cell's text, before a sorted column's arrow with the
// arrow, before a row's first cell with its picture, and inside the rule around it all.
constexpr float kInset = 4;
constexpr float kArrow = 13;
constexpr float kPicture = 20;
constexpr float kRule = 1;

ui::Icon iconOf(description::Picture picture) {
  switch (picture) {
  case description::Picture::Folder:
    return ui::Icon::Folder;
  case description::Picture::File:
    return ui::Icon::File;
  default:
    return ui::Icon::None;
  }
}
} // namespace

OutputTable::OutputTable(description::Output output, const TableStyle &style)
    : style_(style), output_(std::move(output)), order_(output_.table.rows.size()) {
  std::iota(order_.begin(), order_.end(), size_t(0));
  sort_.set({table().order.column, table().order.descending});
}

uint32_t OutputTable::footerLines(float cell) const {
  return commanded() ? static_cast<uint32_t>(std::ceil((kFooter + growth()) / cell)) : 0;
}

uint32_t OutputTable::linesFor(float cell) const {
  auto rows = static_cast<float>(order_.size() + 1);
  auto row = std::max(cell, kRow + growth());
  return static_cast<uint32_t>(std::ceil(rows * row / cell)) + footerLines(cell);
}

void OutputTable::measureColumns() {
  measured_ = style_.opened;
  tree_.measure([this](std::string_view text) { return style_.faces->measure(text); });
  tree_.measureStyle(ui::LabelStyle::Tabular,
                     [this](std::string_view text) { return style_.faces->measureTabular(text); });
  tree_.textGrowth(growth());
  natural_.clear();
  for (size_t index = 0; index < table().columns.size(); ++index) {
    const auto &column = table().columns[index];
    float widest = 0;
    bool pictured = false;
    for (const auto &row : table().rows) {
      const auto &cell = row.cells[index];
      widest = std::max(widest, column.numeric ? style_.faces->measureTabular(cell)
                                               : style_.faces->measure(cell));
      pictured = pictured || (index == 0 && row.picture != description::Picture::None);
    }
    if (column.meter) {
      widest = std::max(widest, style_.faces->measureTabular("100.0%")) + kMeter + kInset;
    }
    widest += pictured ? kPicture : 0;
    widest = std::max(widest, style_.faces->measure(column.title) + kArrow);
    natural_.push_back(std::ceil(widest) + 2 * kInset);
  }
}

// The columns at their natural widths, or where those are more than there is, the widest cut to one
// width that fits, so that a long name is cut before a size is.
std::vector<float> OutputTable::widthsWithin(float width) const {
  auto widths = natural_;
  auto left = width;
  auto narrower = widths;
  std::ranges::sort(narrower);
  for (size_t index = 0; index < narrower.size(); ++index) {
    auto share = left / static_cast<float>(narrower.size() - index);
    if (narrower[index] > share) {
      for (auto &each : widths) {
        each = std::min(each, std::floor(share));
      }
      break;
    }
    left -= narrower[index];
  }
  return widths;
}

void OutputTable::layout(float width, float height, float cell) {
  if (!style_.faces) {
    return;
  }
  if (measured_ != style_.opened) {
    measureColumns();
  }
  widths_ = widthsWithin(std::max(0.0f, width - 2 * kRule));
  auto columns = std::accumulate(widths_.begin(), widths_.end(), 0.0f) + 2 * kRule;
  width_ = std::min(width, std::max(columns, commanded() ? kNarrowest : 0.0f));
  if (width_ > columns) {
    widths_.front() += width_ - columns;
  }
  height_ = height;
  footer_ = static_cast<float>(footerLines(cell)) * cell;
  row_ = std::max(1.0f, (height - footer_ - 2 * kRule) / static_cast<float>(order_.size() + 1));
  declare();
  ++revision_;
}

const description::Row *OutputTable::chosen() const {
  auto selected = selected_.get();
  return selected && *selected < order_.size() ? &table().rows[order_[*selected]] : nullptr;
}

ui::Element OutputTable::view() {
  ui::Table shown;
  for (size_t index = 0; index < table().columns.size(); ++index) {
    const auto &column = table().columns[index];
    shown.columns.push_back({.key = column.key,
                             .title = column.title,
                             .width = ui::fixed(widths_[index]),
                             .alignEnd = column.alignEnd,
                             .numeric = column.numeric,
                             .meter = column.meter});
  }
  shown.count = order_.size();
  shown.row = [this](size_t index) {
    const auto &row = table().rows[order_[index]];
    return ui::TableRow{.icon = iconOf(row.picture),
                        .cells = row.cells,
                        .identity = std::to_string(order_[index]),
                        .values = row.values};
  };
  shown.selected = selected_.bind();
  shown.sort = sort_.bind();
  shown.sorted = {lifetime_.token(), [this] { sort(); }};
  shown.rowHeight = row_;
  shown.scrolls = false;
  ui::Action opened;
  if (commanded()) {
    opened = {lifetime_.token(), [this] { ask(0); }};
  }
  auto rows = ui::table("rows", std::move(shown), std::move(opened));
  rows.width = ui::fixed(width_);
  rows.height = ui::fixed(height_ - footer_);
  std::vector<ui::Element> parts;
  parts.push_back(std::move(rows));

  if (commanded()) {
    const auto *row = chosen();
    std::vector<ui::Element> controls;
    for (size_t index = 0; index < table().commands.size(); ++index) {
      controls.push_back(ui::button("command" + std::to_string(index),
                                    table().commands[index].title,
                                    {lifetime_.token(), [this, index] { ask(index); }},
                                    ready_ && row && !row->identity.empty()));
    }
    auto name = ui::label("chosen", row ? row->cells.front() : "Choose a row");
    name.width = ui::fill();
    controls.push_back(std::move(name));
    auto footer = ui::row("commands", std::move(controls));
    footer.width = ui::fixed(width_);
    footer.height = ui::fixed(footer_);
    parts.push_back(std::move(footer));
  }
  return ui::column("output", std::move(parts), {.gap = 0});
}

void OutputTable::declare() {
  if (style_.faces) {
    tree_.update(view());
    tree_.layout(width_, height_, 0);
  }
}

// Orders the rows by the header pressed, keeping the row chosen.
void OutputTable::sort() {
  const auto *row = chosen();
  auto sort = sort_.get();
  order_ = description::ordered(table(), {sort.column, sort.descending});
  if (row) {
    auto place = std::ranges::find(order_, static_cast<size_t>(row - table().rows.data()));
    selected_.set(static_cast<size_t>(place - order_.begin()));
  }
}

void OutputTable::ask(size_t command) {
  const auto *row = chosen();
  if (ready_ && row && !row->identity.empty()) {
    asked_ = {table().commands[command], row->identity};
  }
}

std::optional<OutputTable::Asked> OutputTable::takeAsked() {
  return std::exchange(asked_, std::nullopt);
}

bool OutputTable::accept(const window::Event &event) {
  if (!style_.faces) {
    return false;
  }
  auto changed = input_.accept(tree_, event);
  if (changed) {
    declare();
    ++revision_;
  }
  return changed;
}

bool OutputTable::ready(bool ready) {
  if (std::exchange(ready_, ready) == ready || !commanded() || !chosen()) {
    return false;
  }
  declare();
  ++revision_;
  return true;
}

void OutputTable::choose(size_t row) {
  if (selected_.get() != row && row < order_.size()) {
    selected_.set(row);
    declare();
    ++revision_;
  }
}

std::string OutputTable::textOf(size_t row) const {
  std::string text;
  for (const auto &cell : table().rows[order_[row]].cells) {
    text += (text.empty() ? "" : " ") + cell;
  }
  return text;
}

float OutputTable::middleOf(size_t row) const {
  return kRule + (static_cast<float>(row) + 1.5f) * row_;
}

void OutputTable::paint(SkCanvas &canvas) const {
  if (!style_.faces) {
    return;
  }
  auto scale = static_cast<float>(style_.faces->scale()) / window::kUnitScale;
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(SkRect::MakeWH(std::round(width_ * scale), std::round(height_ * scale)));
  (void)ui::paint(canvas, tree_, *style_.faces, style_.pictures, style_.colors);
}
} // namespace desktop::terminal

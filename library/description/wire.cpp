/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Descriptions in messages
 *   Desktop Description Library
 **********************************************************/
#include <cmath>
#include <description/wire.h>
#include <limits>

namespace desktop::description {
namespace {

// The enumerations are declared in the same order on both sides.
template <typename To, typename From> To as(From value) {
  return static_cast<To>(static_cast<uint16_t>(value));
}

// The first `limit` bytes of `value`, cut back to a character's end.
std::string_view cut(std::string_view value, size_t limit) {
  if (value.size() <= limit) {
    return value;
  }
  while (limit > 0 && (static_cast<unsigned char>(value[limit]) & 0xc0) == 0x80) {
    --limit;
  }
  return value.substr(0, limit);
}

std::string textOf(capnp::Text::Reader text) { return {text.cStr(), text.size()}; }

Area readArea(::Description::Area::Reader from) {
  return {from.getX(), from.getY(), from.getWidth(), from.getHeight()};
}

void write(const Row &row, ::Description::Row::Builder into) {
  auto cells = into.initCells(static_cast<unsigned>(row.cells.size()));
  for (unsigned index = 0; index < cells.size(); ++index) {
    auto cell = cut(row.cells[index], kMaximumValue);
    cells.set(index, capnp::Text::Reader(cell.data(), cell.size()));
  }
  if (!row.values.empty()) {
    auto values = into.initValues(static_cast<unsigned>(row.values.size()));
    for (unsigned index = 0; index < values.size(); ++index) {
      values.set(index, row.values[index].value_or(std::numeric_limits<double>::quiet_NaN()));
    }
  }
  if (!row.identity.empty()) {
    into.setIdentity(row.identity);
  }
  into.setPicture(as<::Description::Picture>(row.picture));
  into.setDepth(row.depth);
  into.setDisclosure(as<::Description::Disclosure>(row.disclosure));
  into.setSelected(row.selected);
}

void read(::Description::Row::Reader from, Row &into) {
  into = {};
  auto cells = from.getCells();
  into.cells.reserve(cells.size());
  for (auto cell : cells) {
    into.cells.push_back(textOf(cell));
  }
  auto values = from.getValues();
  into.values.reserve(values.size());
  for (auto value : values) {
    into.values.push_back(std::isfinite(value) ? std::optional(value) : std::nullopt);
  }
  into.identity = textOf(from.getIdentity());
  into.picture = as<Picture>(from.getPicture());
  into.depth = from.getDepth();
  into.disclosure = as<Disclosure>(from.getDisclosure());
  into.selected = from.getSelected();
}

} // namespace

void write(Area area, ::Description::Area::Builder into) {
  if (area.empty()) {
    area = {};
  }
  into.setX(area.x);
  into.setY(area.y);
  into.setWidth(area.width);
  into.setHeight(area.height);
}

void write(const Table &table, ::Description::Table::Builder into) {
  auto columns = into.initColumns(static_cast<unsigned>(table.columns.size()));
  for (unsigned index = 0; index < columns.size(); ++index) {
    const auto &column = table.columns[index];
    auto written = columns[index];
    written.setKey(column.key);
    written.setTitle(column.title);
    written.setAlignEnd(column.alignEnd);
    written.setNumeric(column.numeric);
    written.setMeter(column.meter);
  }
  if (!table.order.column.empty()) {
    auto order = into.initOrder();
    order.setColumn(table.order.column);
    order.setDescending(table.order.descending);
  }
  into.setCount(table.count);
  into.setFirst(table.first);
  auto rows = into.initRows(static_cast<unsigned>(table.rows.size()));
  for (unsigned index = 0; index < rows.size(); ++index) {
    write(table.rows[index], rows[index]);
  }
  auto commands = into.initCommands(static_cast<unsigned>(table.commands.size()));
  for (unsigned index = 0; index < commands.size(); ++index) {
    const auto &command = table.commands[index];
    commands[index].setTitle(command.title);
    commands[index].setCommand(command.command);
    commands[index].setPath(command.path);
  }
  into.setSorts(table.sorts);
}

void write(const Control &control, ::Description::Node::Builder into) {
  into.setRole(as<::Description::Role>(control.role));
  into.setName(control.name);
  into.setDescription(control.description);
  auto value = cut(control.value, kMaximumValue);
  into.setValue(capnp::Text::Reader(value.data(), value.size()));
  into.setValueCut(value.size() < control.value.size());
  auto options = into.initOptions(static_cast<unsigned>(control.options.size()));
  for (unsigned index = 0; index < options.size(); ++index) {
    options.set(index, control.options[index]);
  }
  into.setMinimum(control.minimum);
  into.setMaximum(control.maximum);
  into.setCurrent(control.current);
  into.setChecked(as<::Description::Checked>(control.checked));
  into.setEnabled(control.enabled);
  into.setFocusable(control.focusable);
  into.setFocused(control.focused);
  into.setPressed(control.pressed);
  into.setExpanded(control.expanded);
  into.setSecret(control.secret);
  into.setIsDefault(control.isDefault);
  into.setSettable(control.settable);
  into.setHeading(control.heading);
  auto actions = into.initActions(static_cast<unsigned>(control.actions.size()));
  for (unsigned index = 0; index < actions.size(); ++index) {
    actions.set(index, as<::Description::Action>(control.actions[index]));
  }
  if (control.table) {
    write(*control.table, into.initTable());
  }
  if (control.lines) {
    write(*control.lines, into.initLines());
  }
  if (control.image) {
    write(*control.image, into.initImage());
  }
}

void write(const Lines &lines, ::Description::Lines::Builder into) {
  into.setCount(lines.count);
  into.setFirst(lines.first);
  auto given = into.initLines(static_cast<unsigned>(lines.lines.size()));
  for (unsigned index = 0; index < given.size(); ++index) {
    auto line = cut(lines.lines[index], kMaximumValue);
    given.set(index, capnp::Text::Reader(line.data(), line.size()));
  }
}

void write(const Image &image, ::Description::Image::Builder into) {
  into.setIdentity(image.identity);
  into.setWidth(image.width);
  into.setHeight(image.height);
}

void read(::Description::Lines::Reader from, Lines &into) {
  into = {.count = from.getCount(), .first = from.getFirst(), .lines = {}};
  for (auto line : from.getLines()) {
    into.lines.push_back(textOf(line));
  }
}

void read(::Description::Image::Reader from, Image &into) {
  into = {.identity = from.getIdentity(), .width = from.getWidth(), .height = from.getHeight()};
}

void read(::Description::Table::Reader from, Table &into) {
  into = {};
  for (auto column : from.getColumns()) {
    into.columns.push_back({textOf(column.getKey()), textOf(column.getTitle()),
                            column.getAlignEnd(), column.getNumeric(), column.getMeter()});
  }
  into.order = {textOf(from.getOrder().getColumn()), from.getOrder().getDescending()};
  into.count = from.getCount();
  into.first = from.getFirst();
  auto rows = from.getRows();
  into.rows.resize(rows.size());
  for (unsigned index = 0; index < rows.size(); ++index) {
    read(rows[index], into.rows[index]);
  }
  for (auto command : from.getCommands()) {
    into.commands.push_back(
        {textOf(command.getTitle()), textOf(command.getCommand()), command.getPath()});
  }
  into.sorts = from.getSorts();
}

void read(::Description::Node::Reader from, Node &into) {
  into = {};
  into.path = textOf(from.getPath());
  into.role = as<Role>(from.getRole());
  into.name = textOf(from.getName());
  into.description = textOf(from.getDescription());
  into.value = textOf(from.getValue());
  into.valueCut = from.getValueCut();
  for (auto option : from.getOptions()) {
    into.options.push_back(textOf(option));
  }
  into.minimum = from.getMinimum();
  into.maximum = from.getMaximum();
  into.current = from.getCurrent();
  into.checked = as<Checked>(from.getChecked());
  into.enabled = from.getEnabled();
  into.focusable = from.getFocusable();
  into.focused = from.getFocused();
  into.pressed = from.getPressed();
  into.expanded = from.getExpanded();
  into.secret = from.getSecret();
  into.isDefault = from.getIsDefault();
  into.settable = from.getSettable();
  into.heading = from.getHeading();
  for (auto action : from.getActions()) {
    into.actions.push_back(as<Action>(action));
  }
  into.bounds = readArea(from.getBounds());
  into.shown = readArea(from.getShown());
  into.childCount = from.getChildCount();
  if (from.hasTable()) {
    read(from.getTable(), into.table.emplace());
  }
  if (from.hasLines()) {
    read(from.getLines(), into.lines.emplace());
  }
  if (from.hasImage()) {
    read(from.getImage(), into.image.emplace());
  }
  auto children = from.getChildren();
  into.children.resize(children.size());
  for (unsigned index = 0; index < children.size(); ++index) {
    read(children[index], into.children[index]);
  }
}

// Its bytes, a terminator and padding to a word, and a pointer.
size_t costOf(std::string_view text) { return (text.size() + 1 + 7) / 8 * 8 + 8; }

size_t costOfLine(std::string_view line) { return costOf(cut(line, kMaximumValue)); }

size_t costOf(const Row &row) {
  // The row's structure and its lists' headers, then its text and values.
  size_t cost = 48 + costOf(row.identity) + 8 * row.values.size();
  for (const auto &cell : row.cells) {
    cost += costOf(cut(cell, kMaximumValue));
  }
  return cost;
}

size_t costOf(const Control &control) {
  // The node's structure, its two areas and its lists' headers, then its text.
  size_t cost = 256 + costOf(control.name) + costOf(control.description) +
                costOf(cut(control.value, kMaximumValue)) + 8 * control.actions.size();
  for (const auto &option : control.options) {
    cost += costOf(option);
  }
  if (control.table) {
    cost += 64 + costOf(control.table->order.column);
    for (const auto &column : control.table->columns) {
      cost += 24 + costOf(column.key) + costOf(column.title);
    }
    for (const auto &row : control.table->rows) {
      cost += costOf(row);
    }
    for (const auto &command : control.table->commands) {
      cost += 24 + costOf(command.title) + costOf(command.command);
    }
  }
  if (control.lines) {
    cost += 32;
    for (const auto &line : control.lines->lines) {
      cost += costOfLine(line);
    }
  }
  if (control.image) {
    cost += 24;
  }
  return cost;
}
} // namespace desktop::description

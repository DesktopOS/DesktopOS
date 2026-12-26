/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   show: a window laid out in cells
 *   Desktop Automation Utility
 **********************************************************/
#include "layout.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <utility>

namespace desktop::show {
namespace {

using description::Action;
using description::Area;
using description::Checked;
using description::Disclosure;
using description::Node;
using description::Picture;
using description::Role;

// How a window's logical units become cells. A window is drawn no wider than kUnitsToColumn allows,
// so a wide terminal does not spread a small one out. A line of text or a control is about
// kUnitsToRow tall; things whose tops are within kSameLine of each other start on one row; and a
// gap of kApart or more between two things one above the other is a blank row.
constexpr float kUnitsToColumn = 5;
constexpr float kUnitsToRow = 19;
constexpr float kSameLine = 8;
constexpr float kApart = 11;

// The most columns a label or a combo box asks for before it has to be cut or broken into lines.
constexpr int kWidest = 40;

constexpr int kLeastRows = 3;

float right(const Area &area) { return area.x + area.width; }
float bottom(const Area &area) { return area.y + area.height; }

bool actionable(const Node &node) { return node.settable || node.takes(Action::Activate); }

// Where a control is, as numbers that can be counted with, whatever the window says.
Area sane(const Area &area) {
  auto within = [](float value) {
    return std::isfinite(value) ? std::clamp(value, -100000.0f, 100000.0f) : 0;
  };
  return {within(area.x), within(area.y), std::max(0.0f, within(area.width)),
          std::max(0.0f, within(area.height))};
}

int countOf(const description::Table &table) {
  return static_cast<int>(std::min<uint64_t>(table.count, 1 << 20));
}

int rowsFor(float height) {
  return std::max(1, static_cast<int>(std::lround(height / kUnitsToRow)));
}

// What a control is drawn as.
enum class Kind : uint8_t { Text, Line, Field, Lines, Bar, Tabs, Rule, Table, Region, Space };

// Something a window shows, and where it goes. It needs `least` columns and would have `natural`;
// one that stretches takes the share of the width it has in the window. One that grows takes the
// rows left over, up to `most`.
struct Item {
  const Node *node = nullptr;
  Kind kind = Kind::Text;
  Area box;
  int least = 1, natural = 1;
  bool stretches = false, grows = false;
  int most = 1;

  size_t left = 0, top = 0; // Which of the edges its left and top are.
  int column = 0, width = 0, row = 0, height = 1;
  std::vector<std::string> lines; // A Text's, broken to its width.
  std::optional<Laid> inside;     // A Region's.
};

std::string marked(const Node &node) {
  switch (node.checked) {
  case Checked::None:
    return {};
  case Checked::Off:
    return "off";
  case Checked::On:
    return "on";
  case Checked::Mixed:
    return "mixed";
  }
  return {};
}

// The last key of a path, which stands for a control that has no name.
std::string keyOf(const Node &node) { return node.path.substr(node.path.rfind('/') + 1); }

// What a control of one line says.
std::string wording(const Node &node) {
  auto named = node.name.empty() && actionable(node) ? keyOf(node) : node.name;
  auto valued = named;
  if (!node.value.empty()) {
    valued += (named.empty() ? "" : " ") + node.value;
  }
  switch (node.role) {
  case Role::Button:
  case Role::Icon: {
    if (node.role == Role::Icon && !node.takes(Action::Activate)) {
      return valued;
    }
    // The three periods that say more will be asked take one column as an ellipsis.
    if (valued.ends_with("...")) {
      valued.replace(valued.size() - 3, 3, "…");
    }
    auto state = marked(node);
    return "[" + valued + (state.empty() ? "" : ": " + state) + "]";
  }
  case Role::Checkbox:
    return (node.checked == Checked::On      ? "[x] "
            : node.checked == Checked::Mixed ? "[-] "
                                             : "[ ] ") +
           named;
  case Role::RadioButton:
    return (node.checked == Checked::On ? "(•) " : "( ) ") + named;
  case Role::MenuItem:
    return (node.checked == Checked::On ? "✓ " : "  ") + named;
  case Role::ComboBox:
    return node.value + " ▾";
  case Role::SpinBox:
    return node.value + " ↕";
  default:
    return valued;
  }
}

// The tabs of a tab control with the chosen one marked, or it alone where they do not fit.
std::string tabbed(const Node &node, int width) {
  std::string all;
  for (const auto &title : node.options) {
    all += all.empty() ? "" : "  ";
    all += title == node.value ? "[" + title + "]" : title;
  }
  return columnsOf(all) <= width ? all : "‹ " + node.value + " ›";
}

struct Table {
  std::vector<int> widths;
  int titles = 0; // The rows its columns' titles take, one or none.
};

constexpr int kGap = 2;    // Between a table's columns.
constexpr int kChosen = 2; // The mark before a table's selected row, and the space for it.

std::string cellOf(const description::Row &row, size_t column) {
  std::string text = column < row.cells.size() ? row.cells[column] : std::string();
  if (column > 0) {
    return text;
  }
  std::string lead(static_cast<size_t>(std::min(row.depth, 32u)) * 2, ' ');
  lead += row.disclosure == Disclosure::Open     ? "▾ "
          : row.disclosure == Disclosure::Closed ? "▸ "
                                                 : "";
  return lead + text + (row.picture == Picture::Folder ? "/" : "");
}

std::string titleOf(const description::Table &table, size_t index) {
  const auto &column = table.columns[index];
  auto sorted = !column.title.empty() && table.order.column == column.key;
  return column.title + (sorted ? table.order.descending ? " ▾" : " ▴" : "");
}

// A table's columns, as wide as what they hold, with the widest cut first where they do not fit in
// `width` and what is left over given to the first that does not line up at its end.
Table columnsIn(const description::Table &table, std::optional<int> width) {
  Table result;
  int total = kChosen;
  for (size_t index = 0; index < table.columns.size(); ++index) {
    result.titles = table.columns[index].title.empty() ? result.titles : 1;
    auto widest = columnsOf(titleOf(table, index));
    for (const auto &row : table.rows) {
      widest = std::max(widest, columnsOf(cellOf(row, index)));
    }
    result.widths.push_back(widest);
    total += widest + (index ? kGap : 0);
  }
  if (width && !result.widths.empty()) {
    for (; total > *width; --total) {
      auto widest = std::ranges::max_element(result.widths);
      if (*widest <= 1) {
        break;
      }
      --*widest;
    }
    auto first = std::ranges::find(table.columns, false, &description::Column::alignEnd);
    auto index = first == table.columns.end() ? 0 : first - table.columns.begin();
    result.widths[static_cast<size_t>(index)] += std::max(0, *width - total);
  }
  return result;
}

// How much of its size a control needs, by what it is. False for one that shows nothing.
bool measure(Item &item) {
  const auto &node = *item.node;
  auto text = [&](Kind kind, int least) {
    item.kind = kind;
    item.natural = std::max(1, columnsOf(wording(node)));
    item.least = std::min(item.natural, least);
  };
  switch (node.role) {
  case Role::Label: {
    if (node.name.empty()) {
      return false;
    }
    item.kind = Kind::Text;
    int longest = 1;
    for (const auto &line : wrapped(node.name, 1 << 20)) {
      longest = std::max(longest, columnsOf(line));
    }
    item.natural = std::min(longest, kWidest);
    item.least = std::min(item.natural, 10);
    return true;
  }
  case Role::Icon:
    text(Kind::Line, 8);
    return !wording(node).empty();
  case Role::Button:
  case Role::MenuItem:
  case Role::Checkbox:
  case Role::RadioButton:
    text(Kind::Line, 8);
    return true;
  case Role::Graph:
    text(Kind::Line, 8);
    return !wording(node).empty();
  case Role::TextField:
    if (multiline(node)) {
      item.kind = Kind::Lines;
      item.least = item.natural = 12;
      item.stretches = item.grows = true;
      item.height = kLeastRows;
      item.most = std::max(kLeastRows, static_cast<int>(wrapped(node.value, 1 << 20).size()));
      return true;
    }
    item.kind = Kind::Field;
    item.natural = std::clamp(columnsOf(node.value) + 1, 10, 24);
    item.least = 6;
    item.stretches = true;
    // A field with its caption above it is two lines tall.
    item.height = node.bounds.height > 2 * kUnitsToRow - kSameLine && !node.name.empty() ? 2 : 1;
    return true;
  case Role::ComboBox: {
    int widest = columnsOf(node.value);
    for (const auto &option : node.options) {
      widest = std::max(widest, columnsOf(option));
    }
    item.kind = Kind::Field;
    item.natural = std::min(widest + 2, kWidest);
    item.least = std::min(item.natural, 8);
    return true;
  }
  case Role::SpinBox:
    item.kind = Kind::Field;
    item.natural = std::max(8, columnsOf(node.value) + 2);
    item.least = 5;
    return true;
  case Role::ColorPicker:
    item.kind = Kind::Field;
    item.natural = item.least = 6;
    return true;
  case Role::Slider:
  case Role::Meter:
    item.kind = Kind::Bar;
    item.natural = 16;
    item.least = 8;
    item.stretches = true;
    return true;
  case Role::Separator:
    item.kind = Kind::Rule;
    item.stretches = true;
    return node.bounds.width >= node.bounds.height;
  case Role::Table: {
    item.kind = Kind::Table;
    item.stretches = item.grows = true;
    static const description::Table kNone;
    const auto &table = node.table ? *node.table : kNone;
    auto columns = columnsIn(table, std::nullopt);
    int natural = kChosen;
    for (auto width : columns.widths) {
      natural += width + kGap;
    }
    item.natural = std::clamp(natural - kGap, 8, 2 * kWidest);
    item.least = std::min(item.natural, 12);
    auto count = countOf(table);
    item.height = columns.titles + std::clamp(count, 1, kLeastRows);
    item.most = std::max(item.height, columns.titles + count);
    return true;
  }
  default:
    return false;
  }
}

// Gathers what a window shows under a node, stopping at each scroll region, which is laid out by
// itself, and at each table.
void gather(const Node &node, const Node &from, std::vector<Item> &items) {
  auto bounds = sane(node.bounds);
  auto add = [&](Kind kind, Area box) -> Item & {
    Item item;
    item.node = &node;
    item.kind = kind;
    item.box = box;
    items.push_back(std::move(item));
    return items.back();
  };
  if (&node != &from && (node.role == Role::Scroll || node.role == Role::List)) {
    if (!bounds.empty()) {
      auto &item = add(Kind::Region, bounds);
      item.stretches = item.grows = true;
      item.natural = 20;
      item.least = 12;
      item.height = kLeastRows;
    }
    return;
  }
  if (node.role == Role::Tabs) {
    auto box = bounds;
    for (const auto &child : node.children) {
      box.height = std::min(box.height, std::max(1.0f, sane(child.bounds).y - box.y));
    }
    auto &item = add(Kind::Tabs, box);
    item.stretches = true;
    item.natural = std::min(columnsOf(tabbed(node, 1 << 20)), 2 * kWidest);
    item.least = std::min(item.natural, columnsOf(node.value) + 4);
  } else if (node.role == Role::StatusBar) {
    // Keeps its row while it has nothing to say.
    add(Kind::Space, bounds);
  } else if (!bounds.empty()) {
    Item item;
    item.node = &node;
    item.box = bounds;
    if (measure(item)) {
      items.push_back(std::move(item));
    }
  }
  for (const auto &child : node.children) {
    gather(child, from, items);
  }
}

bool beside(const Item &a, const Item &b) {
  auto shared = std::min(bottom(a.box), bottom(b.box)) - std::max(a.box.y, b.box.y);
  return shared > 0.3f * std::min(a.box.height, b.box.height) && b.box.x >= right(a.box) - 1;
}

int gapBetween(const Item &a, const Item &b) {
  return a.grows || b.grows || (a.kind == Kind::Text && b.kind == Kind::Text) ? 2 : 1;
}

// The edges items start at along one axis, each item given the number of its own. Positions within
// `same` of the first at an edge are at it.
std::vector<float> edgesOf(std::vector<Item> &items, float Area::*position, size_t Item::*edge,
                           float same) {
  std::vector<Item *> order;
  for (auto &item : items) {
    order.push_back(&item);
  }
  std::ranges::stable_sort(order, {}, [&](const Item *item) { return item->box.*position; });
  std::vector<float> edges;
  for (auto *item : order) {
    if (edges.empty() || item->box.*position - edges.back() >= same) {
      edges.push_back(item->box.*position);
    }
    item->*edge = edges.size() - 1;
  }
  return edges;
}

// Places items across `width` columns, in proportion to the window as far as what each needs
// allows, so that what starts at one edge in the window does here too. `ease` is how much of what
// each would have it needs, from 1 for all to 0 for the least. False if they do not fit.
bool across(std::vector<Item> &items, const std::vector<float> &edges, Area area, int width,
            float ease) {
  auto needs = [&](const Item &item) {
    return item.least + static_cast<int>(static_cast<float>(item.natural - item.least) * ease);
  };
  // For each edge, how far left and right it can be, given what is beside what.
  std::vector<int> least(edges.size(), 0), most(edges.size(), width);
  for (size_t edge = 0; edge < edges.size(); ++edge) {
    for (const auto &item : items) {
      if (item.left != edge) {
        continue;
      }
      if (least[edge] + needs(item) > width) {
        return false;
      }
      for (const auto &other : items) {
        if (other.left > edge && beside(item, other)) {
          least[other.left] =
              std::max(least[other.left], least[edge] + needs(item) + gapBetween(item, other));
        }
      }
    }
  }
  for (size_t edge = edges.size(); edge-- > 0;) {
    for (const auto &item : items) {
      if (item.left != edge) {
        continue;
      }
      most[edge] = std::min(most[edge], width - needs(item));
      for (const auto &other : items) {
        if (other.left > edge && beside(item, other)) {
          most[edge] =
              std::min(most[edge], most[other.left] - needs(item) - gapBetween(item, other));
        }
      }
    }
  }
  auto scale = static_cast<float>(width) / std::max(1.0f, area.width);
  std::vector<int> at(edges.size(), 0);
  for (size_t edge = 0; edge < edges.size(); ++edge) {
    auto wanted = static_cast<int>(std::lround((edges[edge] - area.x) * scale));
    at[edge] = std::min(std::max(at[edge], wanted), most[edge]);
    if (at[edge] < 0) {
      return false;
    }
    for (const auto &item : items) {
      if (item.left != edge) {
        continue;
      }
      for (const auto &other : items) {
        if (other.left > edge && beside(item, other)) {
          at[other.left] =
              std::max(at[other.left], at[edge] + needs(item) + gapBetween(item, other));
        }
      }
    }
  }
  for (auto &item : items) {
    item.column = at[item.left];
    auto room = width - item.column;
    for (const auto &other : items) {
      if (beside(item, other)) {
        room = std::min(room, at[other.left] - gapBetween(item, other) - item.column);
      }
    }
    auto share = static_cast<int>(std::lround((right(item.box) - area.x) * scale)) - item.column;
    item.width = std::min(room, item.stretches            ? std::max(share, needs(item))
                                : item.kind == Kind::Text ? room
                                                          : item.natural);
  }
  return true;
}

// Places items one below the other, where the terminal is too narrow for the window's columns.
void below(std::vector<Item> &items, int width) {
  std::ranges::stable_sort(items, {},
                           [](const Item &item) { return std::pair(item.top, item.box.x); });
  for (size_t index = 0; index < items.size(); ++index) {
    items[index].top = index;
    items[index].column = 0;
    items[index].width = items[index].stretches || items[index].kind == Kind::Text
                             ? width
                             : std::min(width, items[index].natural);
  }
}

// Gives what is drawn over something else in the window, as a notice is, a row of its own after it.
void separate(std::vector<Item> &items) {
  std::vector<Item *> order;
  for (auto &item : items) {
    order.push_back(&item);
  }
  std::ranges::stable_sort(order, {}, [](const Item *item) { return item->top; });
  size_t next = 0;
  for (size_t start = 0; start < order.size();) {
    auto end = start;
    while (end < order.size() && order[end]->top == order[start]->top) {
      ++end;
    }
    std::vector<size_t> levels;
    size_t deepest = 0;
    for (auto index = start; index < end; ++index) {
      size_t level = 0;
      for (auto before = start; before < index; ++before) {
        const auto &a = *order[before], &b = *order[index];
        if (a.column < b.column + b.width && b.column < a.column + a.width) {
          level = std::max(level, levels[before - start] + 1);
        }
      }
      levels.push_back(level);
      deepest = std::max(deepest, level);
    }
    for (auto index = start; index < end; ++index) {
      order[index]->top = next + levels[index - start];
    }
    next += deepest + 1;
    start = end;
  }
}

// Places items down the canvas, each below what is above it, and returns the rows they take.
int down(std::vector<Item> &items) {
  std::vector<Item *> order;
  size_t edges = 0;
  for (auto &item : items) {
    order.push_back(&item);
    edges = std::max(edges, item.top + 1);
  }
  std::ranges::stable_sort(order, {}, [](const Item *item) { return item->top; });
  std::vector<int> rows(edges, 0);
  int total = 0;
  // An edge's row is settled by the time an item at it is reached, as only those before move it.
  for (size_t index = 0; index < order.size(); ++index) {
    auto &item = *order[index];
    item.row = rows[item.top];
    total = std::max(total, item.row + item.height);
    for (size_t after = index + 1; after < order.size(); ++after) {
      auto &other = *order[after];
      if (other.top == item.top || item.column >= other.column + other.width ||
          other.column >= item.column + item.width) {
        continue;
      }
      auto apart =
          other.box.y - bottom(item.box) >= kApart || (other.node->heading && !item.node->heading);
      rows[other.top] = std::max(rows[other.top], item.row + item.height + (apart ? 1 : 0));
    }
  }
  return total;
}

Laid layIn(const Node &root, int width, std::optional<int> height, const Look &look,
           const std::string &region);

// Shares out the rows left in `height` between the items that grow.
void grow(std::vector<Item> &items, std::optional<int> height) {
  std::vector<int> least;
  for (const auto &item : items) {
    least.push_back(item.height);
  }
  auto give = [&](int extra) {
    for (size_t index = 0; index < items.size(); ++index) {
      auto &item = items[index];
      if (item.grows) {
        // Without a height, a table is as tall as in the window, and a region holds everything.
        auto wanted = height                      ? least[index] + extra
                      : item.kind == Kind::Region ? item.most
                                                  : rowsFor(item.box.height);
        item.height = std::clamp(wanted, least[index], std::max(least[index], item.most));
      }
    }
    return down(items);
  };
  if (!height) {
    give(0);
    return;
  }
  int fits = 0, tooMany = *height + 1;
  while (tooMany - fits > 1) {
    auto middle = (fits + tooMany) / 2;
    (give(middle) <= *height ? fits : tooMany) = middle;
  }
  give(fits);
}

// Moves a view of `shown` rows from `offset` the least it takes to have `rows` rows from `row` in
// view, and keeps it within `total`.
int revealed(int offset, int row, int rows, int shown, int total) {
  offset = std::max(offset, row + rows - shown);
  offset = std::min(offset, row);
  return std::clamp(offset, 0, std::max(0, total - shown));
}

int scrolledTo(const Look &look, const std::string &path) {
  auto found = look.scrolled.find(path);
  return found == look.scrolled.end() ? 0 : found->second;
}

// The part of what is typed that fits in `width` columns with the caret in view, and the caret's
// column in it.
std::pair<std::string, int> typed(const Typing &typing, int width) {
  auto before = typing.text.substr(0, typing.caret);
  auto after = typing.text.substr(typing.caret);
  if (typing.secret) {
    before.assign(static_cast<size_t>(columnsOf(before)), '*');
    after.assign(static_cast<size_t>(columnsOf(after)), '*');
  }
  while (columnsOf(before) >= width && !before.empty()) {
    size_t end = 1;
    while (end < before.size() && (static_cast<unsigned char>(before[end]) & 0xc0) == 0x80) {
      ++end;
    }
    before.erase(0, end);
  }
  return {before + after, columnsOf(before)};
}

void drawTable(const Item &item, const Look &look, Laid &laid) {
  static const description::Table kNone;
  const auto &node = *item.node;
  const auto &table = node.table ? *node.table : kNone;
  auto columns = columnsIn(table, item.width);
  auto focused = look.focus == node.path;
  auto shown = item.height - columns.titles;
  auto count = countOf(table);
  auto offset = std::clamp(scrolledTo(look, node.path), 0, std::max(0, count - shown));
  if (auto selected = selectedRow(node)) {
    offset = revealed(offset, *selected, 1, shown, count);
  }
  laid.scrolled[node.path] = offset;
  laid.rows[node.path] = shown;

  auto line = [&](int row, auto &&text, const Style &style) {
    int column = item.column + kChosen;
    for (size_t index = 0; index < columns.widths.size(); ++index) {
      auto cell = text(index);
      auto width = columns.widths[index];
      auto lead = table.columns[index].alignEnd ? std::max(0, width - columnsOf(cell)) : 0;
      laid.canvas.put(row, column + lead, cell, style,
                      std::min(width - lead, item.column + item.width - column));
      column += width + kGap;
    }
  };
  if (columns.titles) {
    laid.canvas.style(item.row, item.column, item.width, {.underline = true});
    line(item.row, [&](size_t index) { return titleOf(table, index); },
         {.bold = focused, .underline = true});
  }
  if (count == 0) {
    laid.canvas.put(item.row + columns.titles, item.column + kChosen, "(none)",
                    {.reverse = focused, .faint = true}, item.width - kChosen);
  }
  for (int each = 0; each < shown; ++each) {
    auto index = static_cast<int64_t>(offset) + each - static_cast<int64_t>(table.first);
    if (index < 0 || index >= static_cast<int64_t>(table.rows.size())) {
      continue;
    }
    const auto &row = table.rows[static_cast<size_t>(index)];
    auto at = item.row + columns.titles + each;
    Style style{.reverse = focused && row.selected, .faint = !node.enabled};
    laid.canvas.style(at, item.column, item.width, style);
    laid.canvas.put(at, item.column, row.selected ? "›" : " ", style, 1);
    line(at, [&](size_t column) { return cellOf(row, column); }, style);
  }
}

void drawItem(const Item &item, const Look &look, Laid &laid) {
  const auto &node = *item.node;
  auto &canvas = laid.canvas;
  auto focused = !look.focus.empty() && look.focus == node.path;
  Style style{.reverse = focused};
  // A label takes no input, which does not make it unavailable.
  style.faint = !node.enabled && node.role != Role::Label && node.role != Role::Icon &&
                node.role != Role::Meter && node.role != Role::Graph;
  if (focused && look.typing) {
    auto row = item.row + item.height - 1;
    if (item.height > 1) {
      canvas.put(item.row, item.column, node.name, {}, item.width);
    }
    canvas.style(row, item.column, item.width, {.field = true});
    auto [text, caret] = typed(*look.typing, item.width);
    canvas.put(row, item.column, text, {.field = true}, item.width);
    laid.caret = {row, item.column + caret};
    return;
  }
  switch (item.kind) {
  case Kind::Text:
    for (size_t index = 0; index < item.lines.size(); ++index) {
      canvas.put(item.row + static_cast<int>(index), item.column, item.lines[index],
                 {.bold = node.heading}, item.width);
    }
    return;
  case Kind::Line:
    style.bold = node.isDefault;
    style.faint = style.faint || (node.role == Role::Icon && !node.enabled && node.value.empty());
    canvas.put(item.row, item.column, wording(node), style, item.width);
    return;
  case Kind::Field: {
    auto row = item.row;
    if (item.height > 1) {
      canvas.put(row++, item.column, node.name, {}, item.width);
    }
    style.field = node.role == Role::TextField;
    style.underline = !style.field;
    canvas.style(row, item.column, item.width, style);
    if (node.role == Role::ColorPicker) {
      uint32_t color = 0;
      auto known = node.value.size() == 7 && node.value.front() == '#';
      for (size_t index = 1; known && index < node.value.size(); ++index) {
        auto digit =
            std::string_view("0123456789abcdef")
                .find(static_cast<char>(node.value[index] >= 'A' && node.value[index] <= 'F'
                                            ? node.value[index] + 32
                                            : node.value[index]));
        known = digit != std::string_view::npos;
        color = color << 4 | static_cast<uint32_t>(digit & 0xf);
      }
      if (known) {
        canvas.style(row, item.column, item.width - 2, {.color = color});
      }
      canvas.put(row, item.column + item.width - 2, " ▾", style, 2);
      return;
    }
    if (node.role == Role::TextField) {
      auto hint = node.value.empty() && item.height == 1;
      canvas.put(row, item.column, hint ? node.name : node.value,
                 {.field = true, .reverse = focused, .faint = hint || style.faint}, item.width);
      return;
    }
    // Its mark stays at its end, whatever its value leaves room for.
    auto mark = node.role == Role::ComboBox ? "▾" : "↕";
    canvas.put(row, item.column, node.value, style, item.width - 2);
    canvas.put(row, item.column + item.width - 1, mark, style, 1);
    return;
  }
  case Kind::Lines: {
    auto lines = wrapped(node.value, item.width);
    auto offset = std::clamp(scrolledTo(look, node.path), 0,
                             std::max(0, static_cast<int>(lines.size()) - item.height));
    laid.scrolled[node.path] = offset;
    laid.rows[node.path] = item.height;
    if (node.value.empty() && !node.settable) {
      canvas.put(item.row, item.column, "The text is shown only in the window.",
                 {.reverse = focused, .faint = true}, item.width);
      return;
    }
    for (int each = 0; each < item.height; ++each) {
      canvas.style(item.row + each, item.column, item.width, {.underline = focused});
      if (offset + each < static_cast<int>(lines.size())) {
        canvas.put(item.row + each, item.column, lines[static_cast<size_t>(offset + each)],
                   {.underline = focused}, item.width);
      }
    }
    return;
  }
  case Kind::Bar: {
    auto share = (node.current - node.minimum) / (node.maximum - node.minimum);
    share = std::isfinite(share) ? std::clamp(share, 0.0f, 1.0f) : 0;
    auto reading = node.role == Role::Meter ? " " + node.value : std::string();
    auto room = std::max(1, item.width - 2 - columnsOf(reading));
    auto filled = static_cast<size_t>(std::lround(share * static_cast<float>(room)));
    canvas.put(item.row, item.column,
               "[" + std::string(filled, '#') +
                   std::string(static_cast<size_t>(room) - filled, '-') + "]" + reading,
               style, item.width);
    return;
  }
  case Kind::Tabs:
    canvas.put(item.row, item.column, tabbed(node, item.width), style, item.width);
    return;
  case Kind::Rule: {
    std::string rule;
    for (int each = 0; each < item.width; ++each) {
      rule += "─";
    }
    canvas.put(item.row, item.column, rule, {}, item.width);
    return;
  }
  case Kind::Table:
    drawTable(item, look, laid);
    return;
  case Kind::Region: {
    const auto &inside = *item.inside;
    auto total = inside.canvas.height();
    auto offset = std::clamp(scrolledTo(look, node.path), 0, std::max(0, total - item.height));
    for (const auto &place : inside.places) {
      if (place.path == look.focus) {
        offset = revealed(offset, place.row, place.height, item.height, total);
      }
    }
    laid.scrolled[node.path] = offset;
    canvas.paint(inside.canvas, offset, item.height, item.row, item.column);
    if (inside.caret) {
      laid.caret = {item.row + inside.caret->first - offset, item.column + inside.caret->second};
    }
    // What is out of view above and below.
    if (offset > 0) {
      canvas.put(item.row, item.column + item.width - 1, "▴", {}, 1);
    }
    if (offset + item.height < total) {
      canvas.put(item.row + item.height - 1, item.column + item.width - 1, "▾", {}, 1);
    }
    return;
  }
  case Kind::Space:
    return;
  }
}

Laid layIn(const Node &root, int width, std::optional<int> height, const Look &look,
           const std::string &region) {
  Laid laid;
  laid.scrolled = look.scrolled;
  std::vector<Item> items;
  gather(root, root, items);
  if (items.empty() || width <= 0) {
    laid.canvas = Canvas(width, height.value_or(1));
    return laid;
  }

  auto area = sane(root.bounds);
  auto columns = edgesOf(items, &Area::x, &Item::left, 3);
  (void)edgesOf(items, &Area::y, &Item::top, kSameLine);
  auto close = std::min(width, std::max(40, static_cast<int>(area.width / kUnitsToColumn)));
  auto placed = across(items, columns, area, close, 1) || across(items, columns, area, width, 1);
  for (float ease = 0.75f; !placed && ease >= 0; ease -= 0.25f) {
    placed = across(items, columns, area, width, ease);
  }
  if (!placed) {
    below(items, width);
  }
  separate(items);

  for (auto &item : items) {
    if (item.kind == Kind::Text) {
      item.lines = wrapped(item.node->name, item.width);
      item.height = static_cast<int>(item.lines.size());
    } else if (item.kind == Kind::Region) {
      // Its last column is for the marks that say there is more.
      item.inside = layIn(*item.node, item.width - 1, std::nullopt, look, item.node->path);
      item.most = std::max(1, item.inside->canvas.height());
      item.height = std::min(item.height, item.most);
    }
  }
  grow(items, height);
  auto total = down(items);
  laid.canvas = Canvas(width, total);

  for (const auto &item : items) {
    drawItem(item, look, laid);
    const auto &node = *item.node;
    if (item.inside) {
      const auto &inside = *item.inside;
      auto offset = laid.scrolled[node.path];
      for (const auto &[path, scrolled] : inside.scrolled) {
        if (path != node.path) {
          laid.scrolled[path] = scrolled;
        }
      }
      laid.rows.insert(inside.rows.begin(), inside.rows.end());
      for (auto place : inside.places) {
        // One in a region inside this one keeps its place in that.
        place.row += item.row - offset;
        place.column += item.column;
        place.shown = place.shown && place.row >= item.row &&
                      place.row + place.height <= item.row + item.height;
        laid.places.push_back(std::move(place));
      }
    } else if (usable(node)) {
      laid.places.push_back({node.path, region, item.row, item.column, item.width, item.height});
    }
  }
  // Tab goes through a window in the order it declares its controls, which gathering keeps, but
  // `below` puts them in the order they are read.
  return laid;
}
} // namespace

bool multiline(const Node &node) {
  return node.role == Role::TextField &&
         (node.bounds.height > 3 * kUnitsToRow || node.value.contains('\n'));
}

std::optional<int> selectedRow(const Node &table) {
  auto count = table.table ? countOf(*table.table) : 0;
  // A table with a selected row says what its first cell holds.
  if (!count ||
      (table.value.empty() &&
       std::ranges::none_of(table.table->rows, [](const auto &row) { return row.selected; }))) {
    return std::nullopt;
  }
  return std::isfinite(table.current)
             ? static_cast<int>(std::clamp(table.current, 0.0f, static_cast<float>(count - 1)))
             : 0;
}

bool usable(const Node &node) {
  if (!node.enabled || sane(node.bounds).empty()) {
    return false;
  }
  switch (node.role) {
  case Role::Row:
  case Role::Column:
  case Role::Grid:
  case Role::Scroll:
  case Role::List:
  case Role::Menu:
  case Role::StatusBar:
  case Role::Separator:
  case Role::Splitter:
    return false;
  default:
    return actionable(node) || node.focusable;
  }
}

Laid lay(const Node &root, int width, std::optional<int> height, const Look &look) {
  auto laid = layIn(root, width, height, look, {});
  if (!height || laid.canvas.height() == *height) {
    return laid;
  }
  // Taller than the screen, so the whole of it scrolls; or shorter, and at its top.
  auto total = laid.canvas.height();
  auto offset = std::clamp(scrolledTo(look, {}), 0, std::max(0, total - *height));
  for (const auto &place : laid.places) {
    if (place.path == look.focus) {
      offset = revealed(offset, place.row, std::min(place.height, *height), *height, total);
    }
  }
  Canvas view(width, *height);
  view.paint(laid.canvas, offset, *height, 0, 0);
  laid.canvas = std::move(view);
  laid.scrolled[{}] = offset;
  for (auto &place : laid.places) {
    place.row -= offset;
    place.shown = place.shown && place.row >= 0 && place.row + place.height <= *height;
  }
  if (laid.caret) {
    laid.caret->first -= offset;
  }
  return laid;
}
} // namespace desktop::show

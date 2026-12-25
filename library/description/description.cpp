/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Naming, finding, ordering and printing descriptions
 *   Desktop Description Library
 **********************************************************/
#include <algorithm>
#include <description/description.h>
#include <set>

namespace desktop::description {
namespace {

constexpr std::string_view kRoles[] = {
    "row",       "column",      "grid",   "scroll",   "list",        "table",
    "label",     "textField",   "button", "checkbox", "radioButton", "icon",
    "comboBox",  "colorPicker", "slider", "spinBox",  "menu",        "menuItem",
    "separator", "statusBar",   "tabs",   "graph",    "meter",       "splitter"};
constexpr std::string_view kActions[] = {"focus",     "activate", "increment",
                                         "decrement", "expand",   "collapse"};
constexpr std::string_view kChecked[] = {"none", "off", "on", "mixed"};
constexpr std::string_view kPictures[] = {"none", "folder", "file"};

template <size_t count> std::string_view named(const std::string_view (&names)[count], size_t at) {
  return at < count ? names[at] : std::string_view("unknown");
}

char lowered(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
char raised(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }

bool continues(char c) { return (static_cast<unsigned char>(c) & 0xc0) == 0x80; }

// How many characters a cell's text is, which is as many columns as it takes in a terminal unless
// some of them are wide.
size_t lengthOf(std::string_view text) {
  return static_cast<size_t>(std::ranges::count_if(text, [](char c) { return !continues(c); }));
}

bool controls(std::string_view text) {
  return std::ranges::any_of(text, [](char c) {
    auto byte = static_cast<unsigned char>(c);
    return byte < 0x20 || byte == 0x7f;
  });
}

} // namespace

std::string_view nameOf(Role role) { return named(kRoles, static_cast<size_t>(role)); }
std::string_view nameOf(Action action) { return named(kActions, static_cast<size_t>(action)); }
std::string_view nameOf(Checked checked) { return named(kChecked, static_cast<size_t>(checked)); }
std::string_view nameOf(Picture picture) { return named(kPictures, static_cast<size_t>(picture)); }

std::optional<Action> actionNamed(std::string_view name) {
  for (size_t index = 0; index < std::size(kActions); ++index) {
    if (std::ranges::equal(kActions[index], name, {}, lowered, lowered)) {
      return static_cast<Action>(index);
    }
  }
  return std::nullopt;
}

const Node *find(const Node &root, std::string_view path) {
  if (path.empty()) {
    return &root;
  }
  const Node *ending = nullptr;
  auto search = [&](auto &&self, const Node &node) -> const Node * {
    if (node.path == path) {
      return &node;
    }
    if (!ending && node.path.size() > path.size() && node.path.ends_with(path) &&
        node.path[node.path.size() - path.size() - 1] == '/') {
      ending = &node;
    }
    for (const auto &child : node.children) {
      if (const auto *found = self(self, child)) {
        return found;
      }
    }
    return nullptr;
  };
  const auto *exact = search(search, root);
  return exact ? exact : ending;
}

std::optional<size_t> columnOf(const Table &table, std::string_view key) {
  auto found = std::ranges::find(table.columns, key, &Column::key);
  if (found == table.columns.end()) {
    return std::nullopt;
  }
  return static_cast<size_t>(found - table.columns.begin());
}

std::vector<size_t> ordered(const Table &table, const Order &order) {
  std::vector<size_t> result(table.rows.size());
  for (size_t index = 0; index < result.size(); ++index) {
    result[index] = index;
  }
  auto column = columnOf(table, order.column);
  if (!column) {
    return result;
  }
  auto valueOf = [&](const Row &row) {
    return *column < row.values.size() ? row.values[*column] : std::nullopt;
  };
  // A column with a value anywhere is ordered by its values, and one with none by its text.
  bool valued =
      std::ranges::any_of(table.rows, [&](const Row &row) { return valueOf(row).has_value(); });
  std::ranges::stable_sort(result, [&](size_t a, size_t b) {
    const auto &first = table.rows[a], &second = table.rows[b];
    if (valued) {
      auto one = valueOf(first), other = valueOf(second);
      if (!one || !other) {
        return one.has_value() && !other.has_value();
      }
      return order.descending ? *one > *other : *one < *other;
    }
    static const std::string kNothing;
    const auto &one = *column < first.cells.size() ? first.cells[*column] : kNothing;
    const auto &other = *column < second.cells.size() ? second.cells[*column] : kNothing;
    auto before = [](const std::string &x, const std::string &y) {
      return std::ranges::lexicographical_compare(x, y, [](char p, char q) {
        return static_cast<unsigned char>(lowered(p)) < static_cast<unsigned char>(lowered(q));
      });
    };
    return order.descending ? before(other, one) : before(one, other);
  });
  return result;
}

std::string textOf(const Table &table) {
  std::vector<std::string> titles;
  std::vector<size_t> widths;
  for (const auto &column : table.columns) {
    auto &title = titles.emplace_back(column.title);
    std::ranges::transform(title, title.begin(), raised);
    widths.push_back(lengthOf(title));
  }
  for (const auto &row : table.rows) {
    for (size_t index = 0; index < widths.size() && index < row.cells.size(); ++index) {
      widths[index] = std::max(widths[index], lengthOf(row.cells[index]));
    }
  }
  std::string text;
  auto line = [&](const std::vector<std::string> &cells) {
    std::string written;
    for (size_t index = 0; index < widths.size() && index < cells.size(); ++index) {
      const auto &cell = cells[index];
      std::string padding(widths[index] - lengthOf(cell), ' ');
      if (index > 0) {
        written += "  ";
      }
      written += table.columns[index].alignEnd ? padding + cell : cell + padding;
    }
    while (written.ends_with(' ')) {
      written.pop_back();
    }
    text += written + "\n";
  };
  if (std::ranges::any_of(titles, [](const std::string &title) { return !title.empty(); })) {
    line(titles);
  }
  for (const auto &row : table.rows) {
    line(row.cells);
  }
  return text;
}

bool sound(const Table &table) {
  if (table.columns.empty() || table.first != 0 || table.count != table.rows.size()) {
    return false;
  }
  std::set<std::string_view> keys;
  for (const auto &column : table.columns) {
    if (!keys.insert(column.key).second || controls(column.key) || controls(column.title)) {
      return false;
    }
  }
  for (const auto &row : table.rows) {
    if (row.cells.size() != table.columns.size() ||
        (!row.values.empty() && row.values.size() != table.columns.size()) ||
        controls(row.identity)) {
      return false;
    }
  }
  return std::ranges::none_of(table.commands, [](const Command &command) {
    return command.title.empty() || controls(command.title) || controls(command.command);
  });
}
} // namespace desktop::description

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Naming, finding, ordering and printing descriptions
 *   Desktop Description Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <description/node.h>
#include <desktop/export.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What can be done with a description by looking at it alone, so it is tested on the build machine.
// See library/description/README.md.
namespace desktop::description {

// The words the schema spells them with: "textField", "activate", "on", "folder". actionNamed reads
// one back, ignoring case.
Export std::string_view nameOf(Role role);
Export std::string_view nameOf(Action action);
Export std::string_view nameOf(Checked checked);
Export std::string_view nameOf(Picture picture);
Export std::optional<Action> actionNamed(std::string_view name);

// The node `path` names under `root`, as a window itself finds one: the node whose path it is, or
// else the first, in declaration order, whose path ends with it after a slash. An empty path is the
// root. Null for none.
Export const Node *find(const Node &root, std::string_view path);

// The index of the column with a key, or none.
Export std::optional<size_t> columnOf(const Table &table, std::string_view key);

// The indices of a table's rows in an order: by what their cells in the column come to, where they
// say, and by their text otherwise, ignoring case. Rows without a value come last either way, and
// rows alike keep the order they have. An order by no column of the table's leaves them as they
// are.
Export std::vector<size_t> ordered(const Table &table, const Order &order);

// A table as text: its titles in capitals and then its rows, a line each, in columns as wide as
// their widest cell, two spaces apart, with nothing after a line's last cell. A table whose columns
// have no titles is its rows alone.
Export std::string textOf(const Table &table);

// Whether a table is sound: it has columns, each with a key of its own; each row has a cell for
// each column, and a value for each or none; it holds all of its rows; and nothing in it but its
// cells' text holds a control character. What a program is sent by another is checked with it
// before use.
Export bool sound(const Table &table);
} // namespace desktop::description

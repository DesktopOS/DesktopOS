/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Descriptions in messages
 *   Desktop Description Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <description.capnp.h>
#include <description/node.h>
#include <desktop/export.h>
#include <string_view>

// Reading and writing library/description/description.capnp's structures as the plain values of
// <description/node.h>. A name the schema gained after a program was built reads as "unknown".
namespace desktop::description {

// Writes a control: everything of a node but its path, where it is and what is inside it, which are
// the caller's to give. Its value, and each cell of a table's rows, is cut to kMaximumValue.
Export void write(const Control &control, ::Description::Node::Builder into);
Export void write(const Table &table, ::Description::Table::Builder into);

// Writes an area, an empty one as all zeroes.
Export void write(Area area, ::Description::Area::Builder into);

// Reads a node and those inside it, and a table with the rows it was sent with.
Export void read(::Description::Node::Reader from, Node &into);
Export void read(::Description::Table::Reader from, Table &into);

// About how many bytes a message spends on a control, its table's columns and rows included, on a
// row, and on a piece of text: what a writer with a limit on its message counts.
Export size_t costOf(const Control &control);
Export size_t costOf(const Row &row);
Export size_t costOf(std::string_view text);
} // namespace desktop::description

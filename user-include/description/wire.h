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
// the caller's to give. Its value, each cell of a table's rows and each line are cut to
// kMaximumValue.
Export void write(const Control &control, ::Description::Node::Builder into);
Export void write(const Table &table, ::Description::Table::Builder into);
Export void write(const Lines &lines, ::Description::Lines::Builder into);
Export void write(const Image &image, ::Description::Image::Builder into);

// Writes an area, an empty one as all zeroes.
Export void write(Area area, ::Description::Area::Builder into);

// Reads a node and those inside it, a table with the rows it was sent with, and lines and an image.
Export void read(::Description::Node::Reader from, Node &into);
Export void read(::Description::Table::Reader from, Table &into);
Export void read(::Description::Lines::Reader from, Lines &into);
Export void read(::Description::Image::Reader from, Image &into);

// About how many bytes a message spends on a control, its table's columns and rows included, on a
// row, on a piece of text, and on one of a control's lines: what a writer with a limit on its
// message counts.
Export size_t costOf(const Control &control);
Export size_t costOf(const Row &row);
Export size_t costOf(std::string_view text);
Export size_t costOfLine(std::string_view line);
} // namespace desktop::description

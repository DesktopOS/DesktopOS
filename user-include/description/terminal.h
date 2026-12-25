/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Commands' output as descriptions
 *   Desktop Description Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <description/node.h>
#include <desktop/export.h>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// How a command writes a table that the Terminal draws as one, and how the Terminal reads it. Only
// a Terminal asks for tables, on the pseudoterminal it gives its programs, so a pipe, a file and
// another computer always get text. See library/description/README.md#commands-output.
namespace desktop::description {

// What a command writes: a table, and the text that says the same, which is what copying it gives
// and what is shown where the table cannot be.
struct Output {
  Table table;
  std::string text;

  // The directory it was written in, which the paths its rows are identified by are taken from.
  std::string directory;

  bool operator==(const Output &) const = default;
};

// The most rows, columns and commands a table written has, and the most bytes one takes encoded. A
// command with more to say writes its text.
inline constexpr size_t kMaximumOutputRows = 1000;
inline constexpr size_t kMaximumOutputColumns = 32;
inline constexpr size_t kMaximumOutputCommands = 4;
inline constexpr size_t kMaximumOutputBytes = 1024 * 1024;

// Whether what is written to a descriptor is drawn by a Terminal that draws tables.
Export bool draws(int descriptor);

// Writes a table to a descriptor that draws(). False if it does not draw tables or the table is not
// one it would, with nothing written: the caller then writes the text. The directory is this
// process's unless the output names one. Text the caller has buffered is to be flushed first.
Export bool describe(int descriptor, Output output);

// What a control string (`ESC _ ... ESC \`) that is a piece of a table begins with, and the pieces
// of one, each no longer than kMaximumPiece with its introducer and terminator. `writer` tells
// pieces written by programs at the same time apart. Empty for a table that is not sound or too
// large.
inline constexpr std::string_view kPiece = "describe;";
inline constexpr size_t kMaximumPiece = 4096;
Export std::vector<std::string> piecesOf(const Output &output, uint64_t writer);

// Puts pieces together again. What is not a piece, a table that is not sound and one that is too
// large are dropped, as are the unfinished pieces of all but the last few writers.
class Export OutputReader {
public:
  // Takes what follows kPiece in a control string. The output, once its last piece is here.
  std::optional<Output> take(std::string_view piece);

private:
  static constexpr size_t kMaximumWriters = 4;

  // Each writer's pieces so far, decoded, the writer heard from last at the end.
  std::vector<std::pair<std::string, std::string>> writers_;
};
} // namespace desktop::description

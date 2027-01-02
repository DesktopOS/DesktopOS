/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Mac's display coprocessor says of its display
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::apple_dcp {
// A value of what the coprocessor describes its display with: a number, text, or more of them by
// name or in order. Bytes and flags are numbers and text too.
struct Attribute {
  struct Named;
  int64_t number = 0;
  std::string text;
  std::vector<Named> named;
  std::vector<Attribute> listed;

  // The value called `name`, or null.
  const Attribute *find(const char *name) const;
  int64_t numberOf(const char *name, int64_t otherwise) const;
};
struct Attribute::Named {
  std::string name;
  Attribute value;
};

// Nothing for bytes that are not whole.
std::optional<Attribute> parseAttributes(std::span<const uint8_t> bytes);

// A mode of the display's, and the identifiers the coprocessor is told it by: its timing's and that
// of the colors best sent in it.
struct Mode {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t refreshMillihertz = 0;

  // With variable refresh, how seldom the display shows a picture where no other comes, and
  // otherwise zero. What a display offers has it where it can do so.
  uint32_t minimumRefreshMillihertz = 0;

  uint32_t timing = 0;
  uint32_t color = 0;
  int64_t score = 0;

  // The one the coprocessor prefers, which for a display that is plugged in is the display's.
  bool preferred = false;

  bool operator==(const Mode &) const = default;
};

// The modes in `TimingElements`, the fastest of the display's own size first: those of the size of
// the one the coprocessor prefers, and then the rest.
std::vector<Mode> parseModes(const Attribute &timings);
} // namespace desktop::apple_dcp

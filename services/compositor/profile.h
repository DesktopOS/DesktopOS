/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Display profiles
 *   Desktop Compositor
 **********************************************************/
#pragma once
#include <cstdint>
#include <display/color.h>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

// An ICC profile a person chose for a display, read into what the display engine needs: its matrix
// to XYZ and the curve that encodes for it, its response inverted and then its calibration curves
// (the `vcgt` tag, which skcms does not read). See services/color-proposal.md, Characterizing a
// display.
namespace desktop::compositor::profile {

// `bytes` named `name` as a display's characterization (Source::kProfile), or why it cannot be one.
// A profile of matrix and curves is used as it is; one skcms can use as a destination only by
// approximating it, as one built on lookup tables, is approximated as a matrix and curves.
std::variant<display::color::Characterization, std::string> read(std::span<const uint8_t> bytes,
                                                                 std::string name);

// The `vcgt` tag's curves applied to `value` from 0 to 1 for `channel` (0 red, 1 green, 2 blue):
// a table of 8- or 16-bit entries, one or three channels, or a gamma, least and most per channel.
// Nothing for a tag of neither form; exposed for the host test.
struct Calibration {
  // Per channel, evenly spaced values from 0 to 1, or empty for the formula.
  std::vector<double> tables[3];
  double gamma[3] = {1, 1, 1};
  double least[3] = {0, 0, 0};
  double most[3] = {1, 1, 1};

  double apply(size_t channel, double value) const;
};
std::optional<Calibration> calibration(std::span<const uint8_t> tag);
} // namespace desktop::compositor::profile

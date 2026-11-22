/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The bar's meters
 *   Desktop Meters
 **********************************************************/
#pragma once
#include <bar/item.h>
#include <cstddef>
#include <model.h>
#include <string>

// What the bar's meters show, as plain values the build machine can test. See services/meters.md.
namespace desktop::meters {

// How many readings a meter's graph shows: one to a unit of its 24.
inline constexpr size_t kGraphed = 24;

enum class Meter : uint8_t { Processor, Memory, Gpu };
inline constexpr Meter kMeters[] = {Meter::Processor, Meter::Memory, Meter::Gpu};

// The key a meter's setting, its service name and Activity's page have: `processor` is
// system.meters.processor, bar.processor and activity:processor.
const char *keyOf(Meter meter);
std::string serviceOf(Meter meter);

// The entries every meter's menu ends with: Open Activity on the meter's page, and Hide from the
// Bar, which turns its setting off.
inline constexpr const char *kOpen = "open";
inline constexpr const char *kHide = "hide";

// The item a meter shows from the model's readings while its setting shows it: its picture with a
// graph of the readings beside it, a tooltip and a menu of the figures behind them. Absent while
// its setting hides it, and the GPU's while no GPU's driver reports its use.
bar::State stateOf(Meter meter, bool shown, const activity::Model &model);

// A share from 0 to 1 as a whole percentage: "23%".
std::string wholePercent(float share);
} // namespace desktop::meters

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   When the night light is on
 *   Desktop Compositor
 **********************************************************/
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

// The night light's schedule: from sunset to sunrise where the system's time zone is, or between
// two times of day. Arithmetic only, with the clock passed in, so it is tested on the build
// machine. See services/color-proposal.md, Night light.
namespace desktop::compositor::night {

// system.display's night light: when it is on, and how warm it makes white, in kelvin.
struct Settings {
  enum class Mode { kOff, kSunset, kHours };
  Mode mode = Mode::kOff;
  // Minutes after local midnight, for kHours.
  int from = 21 * 60;
  int to = 7 * 60;
  double kelvin = 3400;

  bool operator==(const Settings &) const = default;
};

// A place, in degrees: north and east are positive.
struct Place {
  double latitude = 0;
  double longitude = 0;
};

// Minutes after midnight in "HH:MM", from 00:00 to 23:59, or nothing.
inline std::optional<int> minutesOf(std::string_view text) {
  if ((text.size() != 5) || (text[2] != ':')) {
    return std::nullopt;
  }
  auto digit = [&](size_t at) { return (text[at] >= '0') && (text[at] <= '9'); };
  if (!digit(0) || !digit(1) || !digit(3) || !digit(4)) {
    return std::nullopt;
  }
  auto hours = (text[0] - '0') * 10 + (text[1] - '0');
  auto minutes = (text[3] - '0') * 10 + (text[4] - '0');
  if ((hours > 23) || (minutes > 59)) {
    return std::nullopt;
  }
  return hours * 60 + minutes;
}

// ISO 6709 degrees as zone1970.tab writes them, ±DDMM or ±DDMMSS for latitude and ±DDDMM or
// ±DDDMMSS for longitude, `degreeDigits` long before the minutes.
inline std::optional<double> degreesOf(std::string_view text, size_t degreeDigits) {
  if ((text.size() != 1 + degreeDigits + 2) && (text.size() != 1 + degreeDigits + 4)) {
    return std::nullopt;
  }
  if ((text[0] != '+') && (text[0] != '-')) {
    return std::nullopt;
  }
  double parts[3] = {};
  size_t at = 1;
  for (size_t part = 0; at < text.size(); ++part) {
    auto digits = part == 0 ? degreeDigits : 2;
    for (size_t index = 0; index < digits; ++index, ++at) {
      if ((text[at] < '0') || (text[at] > '9')) {
        return std::nullopt;
      }
      parts[part] = parts[part] * 10 + (text[at] - '0');
    }
  }
  auto degrees = parts[0] + parts[1] / 60 + parts[2] / 3600;
  return text[0] == '-' ? -degrees : degrees;
}

// Where `zone` is, from the coordinates zone1970.tab gives its principal place: lines of a country
// code, the coordinates, the zone and a comment, tab-separated, with comments after "#". Nothing
// for a zone it does not name, such as UTC.
inline std::optional<Place> placeOf(std::string_view table, std::string_view zone) {
  while (!table.empty()) {
    auto end = table.find('\n');
    auto line = table.substr(0, end);
    table = end == std::string_view::npos ? std::string_view() : table.substr(end + 1);
    if (line.empty() || (line[0] == '#')) {
      continue;
    }
    std::string_view fields[3];
    for (auto &field : fields) {
      auto tab = line.find('\t');
      field = line.substr(0, tab);
      line = tab == std::string_view::npos ? std::string_view() : line.substr(tab + 1);
    }
    if (fields[2] != zone) {
      continue;
    }
    // The longitude starts at the second sign.
    auto split = fields[1].find_first_of("+-", 1);
    if (split == std::string_view::npos) {
      return std::nullopt;
    }
    auto latitude = degreesOf(fields[1].substr(0, split), 2);
    auto longitude = degreesOf(fields[1].substr(split), 3);
    if (!latitude || !longitude) {
      return std::nullopt;
    }
    return Place{*latitude, *longitude};
  }
  return std::nullopt;
}

// The sun on one UTC day at a place: when it rises and sets, in seconds since the epoch, or that it
// stays up or down all day.
struct Sun {
  enum class Kind { kRisesAndSets, kAlwaysUp, kAlwaysDown };
  Kind kind = Kind::kRisesAndSets;
  int64_t rise = 0;
  int64_t set = 0;
};

// NOAA's general solar position calculation (the Global Monitoring Laboratory's "General Solar
// Position Calculations"), at the day's noon, with the sun's edge 0.833° below the horizon for
// refraction and its size. `day` counts days since the epoch; `dayOfYear` is from 1.
inline Sun sunOn(int64_t day, int dayOfYear, Place place) {
  constexpr double kPi = 3.14159265358979323846;
  constexpr double kRadians = kPi / 180;
  auto year = 2 * kPi / 365 * (dayOfYear - 1);
  auto equation = 229.18 * (0.000075 + 0.001868 * std::cos(year) - 0.032077 * std::sin(year) -
                            0.014615 * std::cos(2 * year) - 0.040849 * std::sin(2 * year));
  auto declination = 0.006918 - 0.399912 * std::cos(year) + 0.070257 * std::sin(year) -
                     0.006758 * std::cos(2 * year) + 0.000907 * std::sin(2 * year) -
                     0.002697 * std::cos(3 * year) + 0.00148 * std::sin(3 * year);
  auto latitude = place.latitude * kRadians;
  auto cosine = std::cos(90.833 * kRadians) / (std::cos(latitude) * std::cos(declination)) -
                std::tan(latitude) * std::tan(declination);
  Sun sun;
  if (cosine > 1) {
    sun.kind = Sun::Kind::kAlwaysDown;
    return sun;
  }
  if (cosine < -1) {
    sun.kind = Sun::Kind::kAlwaysUp;
    return sun;
  }
  auto hourAngle = std::acos(cosine) / kRadians;
  auto midnight = day * 86400;
  sun.rise = midnight + static_cast<int64_t>(
                            std::lround((720 - 4 * (place.longitude + hourAngle) - equation) * 60));
  sun.set = midnight + static_cast<int64_t>(
                           std::lround((720 - 4 * (place.longitude - hourAngle) - equation) * 60));
  return sun;
}

// Whether it is night now, and when that next changes, in seconds since the epoch.
struct State {
  bool night = false;
  std::optional<int64_t> changes;
};

// From sunset to sunrise at `place`, at `now`. A day the sun does not rise is night throughout, and
// one it does not set day throughout; their edges are the day's midnights in UTC. `dayOfYear` gives
// the day of the year for days since the epoch.
template <typename DayOfYear> State bySun(int64_t now, Place place, DayOfYear dayOfYear) {
  // Each edge: when, and whether night starts there.
  std::vector<std::pair<int64_t, bool>> edges;
  auto today = now >= 0 ? now / 86400 : (now - 86399) / 86400;
  for (auto day = today - 1; day <= today + 2; ++day) {
    auto sun = sunOn(day, dayOfYear(day), place);
    switch (sun.kind) {
    case Sun::Kind::kRisesAndSets:
      edges.emplace_back(sun.rise, false);
      edges.emplace_back(sun.set, true);
      break;
    case Sun::Kind::kAlwaysUp:
      edges.emplace_back(day * 86400, false);
      break;
    case Sun::Kind::kAlwaysDown:
      edges.emplace_back(day * 86400, true);
      break;
    }
  }
  std::stable_sort(edges.begin(), edges.end(),
                   [](const auto &a, const auto &b) { return a.first < b.first; });
  State state;
  for (const auto &[when, night] : edges) {
    if (when <= now) {
      state.night = night;
    }
  }
  for (const auto &[when, night] : edges) {
    if ((when > now) && (night != state.night)) {
      state.changes = when;
      break;
    }
  }
  return state;
}

// Between `from` and `to`, minutes after local midnight, at `minute` of the local day and `second`
// of that minute, with `now` the same moment in seconds since the epoch. The edge is local time
// reckoned forward from now, so a change of clocks moves it until it is reckoned again.
inline State byHours(int64_t now, int minute, int second, int from, int to) {
  State state;
  if (from == to) {
    return state;
  }
  state.night = from < to ? (minute >= from) && (minute < to) : (minute >= from) || (minute < to);
  auto edge = state.night ? to : from;
  auto ahead = (edge - minute + 1440) % 1440;
  state.changes = now + int64_t{ahead} * 60 - second;
  return state;
}
} // namespace desktop::compositor::night

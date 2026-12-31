/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Regional conventions
 *   Desktop Locale Library
 **********************************************************/
#pragma once
#include <cstdint>
#include <ctime>
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace desktop::base {
class Executor;
}

namespace desktop::settings {
class Store;
}

// How times, dates and numbers are written and how text is sorted, by the conventions of a locale
// and the changes the system.region settings make to them, through ICU. See library/locale.md.
namespace desktop::locale {

enum class HourCycle { kAutomatic, k12, k24 };
enum class Measurement { kAutomatic, kMetric, kUnitedStates, kBritish };

// The system.region settings: a locale by its BCP 47 tag, and what to follow in place of its own
// conventions. The defaults are the schema's.
struct Export Preferences {
  std::string tag = "en-US";
  HourCycle hourCycle = HourCycle::kAutomatic;
  int firstDayOfWeek = -1; // 0 for Sunday to 6 for Saturday, or -1 for the locale's
  Measurement measurement = Measurement::kAutomatic;

  // From a store of the system.region domain. A value the store does not hold keeps its default.
  static Preferences from(const settings::Store &region);

  // The tag with the changes as Unicode extension keywords, such as en-US-u-fw-mon-hc-h23, as ICU
  // takes a locale.
  std::string identifier() const;

  bool operator==(const Preferences &) const = default;
};

// How long a written date or time is. A time is hours and minutes, with seconds from kMedium on; a
// date is numeric (10/21/26), then abbreviated (Oct 21, 2026), long (October 21, 2026) and full
// (Wednesday, October 21, 2026), each as the locale orders and spells them.
enum class Length { kShort, kMedium, kLong, kFull };

// Which letters of a text are capitals: none, all, or the first of each word or of the text alone,
// with the rest small.
enum class Capitals { kNone, kAll, kWords, kFirst };

// One set of preferences' formatters and collator, made as they are first used and kept. Copies
// share them; any thread may use one.
//
// Instants are written in local time as the C library reckons it: the zone TZ names, or the
// system's (services/time.md). The written forms carry no zone; zone() is its abbreviation.
class Export Locale {
public:
  // en-US, as Preferences' defaults have it.
  Locale() : Locale(Preferences()) {}
  explicit Locale(const Preferences &preferences);

  // The system.region settings as they are now. To follow them, see Follower.
  static Locale system();

  const Preferences &preferences() const;

  // What is in effect: the preferences' choice, or else the locale's own.
  bool twentyFourHour() const;
  int firstDayOfWeek() const;      // 0 for Sunday
  Measurement measurement() const; // never kAutomatic

  std::string time(time_t instant, Length length = Length::kShort) const;
  std::string date(time_t instant, Length length = Length::kShort) const;
  std::string dateTime(time_t instant, Length date = Length::kShort,
                       Length time = Length::kShort) const;

  // By an ICU skeleton, which names the fields wanted, such as "MMMd" or "jm", in the locale's
  // order and punctuation. j is the hour in the cycle in effect.
  std::string format(time_t instant, std::string_view skeleton) const;

  // The local zone's abbreviation at the instant, such as PDT, as strftime's %Z has it.
  static std::string zone(time_t instant);

  // With the locale's separators and grouping, and digits after the separator as needed or exactly
  // `fractionDigits` of them.
  std::string number(double value, int fractionDigits = -1) const;
  std::string integer(int64_t value) const;

  // The order of two UTF-8 strings by the locale's collation: below zero when `a` sorts first.
  // `numeric` sorts runs of digits by their value, so file2 comes before file10.
  int compare(std::string_view a, std::string_view b, bool numeric = false) const;

  // UTF-8 text with other capitals, as the locale's language has them. A word begins at a letter
  // with no letter, digit or apostrophe before it.
  std::string capitalize(std::string_view text, Capitals capitals) const;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

// The system.region settings, followed: `changed` runs on the executor's thread after locale() has
// become the new settings' Locale.
class Export Follower {
public:
  Follower(base::Executor &executor, std::function<void()> changed);
  ~Follower();

  Follower(const Follower &) = delete;
  Follower &operator=(const Follower &) = delete;

  const Locale &locale() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace desktop::locale

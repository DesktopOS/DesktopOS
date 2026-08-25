/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Log filtering
 *   Desktop Logger
 **********************************************************/
#pragma once
#include <base/log.h>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::logger {

using base::LogLevel;

// What is kept and what is thrown away.
//
// One default level and any number of per-tag overrides. A line is kept when its level is at or
// above the level in force for its tag, which is that tag's override if it has one and the default
// otherwise.
//
// Separate from everything that sends or receives a message, and tested natively, because it is the
// one part of the Logger that is a decision rather than plumbing. See services/meson.build.
class Filter {
public:
  Filter() = default;

  // Everything at or above this, for a tag with no override of its own.
  void setDefault(LogLevel level) { default_ = level; }
  LogLevel defaultLevel() const { return default_; }

  // Everything at or above this, for one tag. Setting the same tag twice replaces it rather than
  // adding a second entry that the first would hide.
  void set(std::string_view tag, LogLevel level);

  // The level in force for a tag, which is its override or the default.
  LogLevel levelFor(std::string_view tag) const;

  // Whether a line at this level under this tag is kept.
  bool keeps(LogLevel level, std::string_view tag) const { return level >= levelFor(tag); }

  // Reads a level written the way a configuration file writes one, in any case: "info", "WARN",
  // "warning". False for a name that is not one, which a caller reports rather than guessing at.
  static bool parseLevel(std::string_view name, LogLevel &level);

  // The name a level is written as, which is what parseLevel accepts.
  static const char *nameOf(LogLevel level);

private:
  struct Override {
    std::string tag;
    LogLevel level;
  };

  // Info rather than trace, because the default is what a working boot looks like and a working
  // boot should be readable. Anything quieter is a decision somebody makes about their own program.
  LogLevel default_ = LogLevel::kInfo;

  // A vector rather than a map. There are a handful of these, they are set once at startup and read
  // on every line, and a linear walk of a handful of short strings beats hashing one.
  std::vector<Override> overrides_;
};

// Reads `{ "level": "info", "tags": { "VirtioBlock": "trace" } }` into a Filter.
//
// Unknown keys are ignored and a level that does not parse is refused, with `error` saying which --
// a configuration file with a typo in it should say so rather than quietly logging the wrong
// amount. False leaves the filter as it was rather than half applied.
bool readConfiguration(std::string_view json, Filter &filter, std::string &error);
} // namespace desktop::logger

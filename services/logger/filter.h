/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Log filtering
 *   Desktop Logger
 **********************************************************/
#pragma once
#include <base/log.h>
#include <boost/json/object.hpp>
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

// Applies the syntax DESKTOP_LOG is written in -- a default level, then any number of `tag=level`
// overrides, separated by commas -- over a filter.
//
// Over rather than instead of: the file above is what this install keeps and the specification is
// what this run was asked for, so an item that names a tag leaves every other tag as the file left
// it. `ignored` receives the items that named no level, so that the caller can say which, and the
// rest are applied regardless -- see logWalkSpecification for why a misspelling is not fatal here.
void applySpecification(const char *specification, Filter &filter,
                        std::vector<std::string> &ignored);

// Reads the system.log settings, `{ "level": "info", "tags": { "VirtioBlock": "trace" } }`, into a
// Filter.
//
// Unknown keys are ignored and a level that does not parse is refused, with `error` saying which --
// a setting with a typo in it should say so rather than quietly logging the wrong amount. False
// leaves the filter as it was rather than half applied.
bool readSettings(const boost::json::object &settings, Filter &filter, std::string &error);

// The same, out of the system.log schema, whose defaults are its settings. See
// settings/archived.h.
bool readConfiguration(std::string_view schema, Filter &filter, std::string &error);
} // namespace desktop::logger

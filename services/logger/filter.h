/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Log filtering
 *   Desktop Logger
 **********************************************************/
#pragma once
#include <base/log.h>
#include <boost/json/object.hpp>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::logger {

using base::LogLevel;

// Decides what is kept.
//
// One default level and any number of per-tag overrides. A line is kept when its level is at or
// above the level for its tag: the tag's override if it has one, otherwise the default.
//
// Kept separate from messaging and tested natively, since it is the one part of the Logger that
// makes decisions. See services/meson.build.
class Filter {
public:
  // A tag's own level.
  struct Override {
    std::string tag;
    LogLevel level;
  };

  Filter() = default;

  // The minimum level kept for tags without an override.
  void setDefault(LogLevel level) { default_ = level; }
  LogLevel defaultLevel() const { return default_; }

  // The minimum level kept for one tag. Setting a tag again replaces its entry rather than adding a
  // second one that the first would hide.
  void set(std::string_view tag, LogLevel level);

  // Removes a tag's override, so the default applies to it again. False if it had none.
  bool clear(std::string_view tag);

  // Every override, in the order they were first set.
  const std::vector<Override> &overrides() const { return overrides_; }

  // The level for a tag: its override, or the default.
  LogLevel levelFor(std::string_view tag) const;

  // Whether a line at this level and tag is kept.
  bool keeps(LogLevel level, std::string_view tag) const { return level >= levelFor(tag); }

private:
  // Info rather than trace, since the default should keep a working boot's log readable. Anything
  // more verbose is a per-program choice.
  LogLevel default_ = LogLevel::kInfo;

  // A vector rather than a map: there are few entries, rarely changed and read for every line, and
  // a linear scan of a few short strings beats hashing.
  std::vector<Override> overrides_;
};

// The level in force for each tag some program asked about, in memory every program maps read only.
//
// A program checks its own tag's level before formatting each line, so it reads its slot rather
// than asking the Logger, and a changed filter reaches it without a message. Slots are one byte
// each, written and read with relaxed atomics: a program that reads the old level for a moment
// after a change only keeps or drops a line or two by the old rule.
//
// Slot 0 is reserved and always holds trace, for programs asking once every slot is taken. Such a
// program sends every line and the Logger filters them, which is correct and costs a message per
// line it drops.
class Published {
public:
  // `slots` is the shared memory, `count` bytes long, and outlives this.
  Published(uint8_t *slots, size_t count);

  // The slot holding a tag's level, assigned and filled from `filter` on first request. 0 when
  // every slot is taken.
  uint32_t slotFor(std::string_view tag, const Filter &filter);

  // Rewrites every assigned slot, after `filter` changed.
  void update(const Filter &filter);

  // Bytes of `slots`, so the caller can describe the mapping.
  size_t count() const { return count_; }

private:
  void store(size_t slot, LogLevel level);

  uint8_t *slots_;
  size_t count_;

  // Tags in slot order, starting at slot 1.
  std::vector<std::string> tags_;
};

// Applies DESKTOP_LOG syntax (a default level, then any number of comma-separated `tag=level`
// overrides) on top of a filter.
//
// On top of rather than instead of: the settings file is the install's configuration and the
// specification is this run's request, so an item naming a tag leaves other tags as the file set
// them. `ignored` receives items without a level so the caller can report them; the rest are
// applied anyway. See logWalkSpecification for why a misspelling is not fatal here.
void applySpecification(const char *specification, Filter &filter,
                        std::vector<std::string> &ignored);

// Reads the system.log settings, `{ "level": "info", "tags": { "VirtioBlock": "trace" } }`, into a
// Filter.
//
// Unknown keys are ignored and an unparseable level is rejected, with `error` naming it, since a
// typo in a setting should be reported rather than silently log the wrong amount. On failure the
// filter is left unchanged rather than partially updated.
bool readSettings(const boost::json::object &settings, Filter &filter, std::string &error);

// The same, from the system.log schema, whose defaults are its settings. See settings/archived.h.
bool readConfiguration(std::string_view schema, Filter &filter, std::string &error);
} // namespace desktop::logger

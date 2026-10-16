/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Log filter tests
 **********************************************************/
#include "filter.h"

#include <boost/json/parse.hpp>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

using desktop::base::LogLevel;
using desktop::logger::Filter;

int failures;

void check(bool held, const char *what) {
  if (!held) {
    std::fprintf(stderr, "%s\n", what);
    ++failures;
  }
}

// Settings that should be read, and the filter they should produce.
Filter accepted(std::string_view json) {
  Filter filter;
  std::string error;

  if (!desktop::logger::readSettings(boost::json::parse(json).as_object(), filter, error)) {
    std::fprintf(stderr, "A valid configuration was refused: %s.\n", error.c_str());
    ++failures;
  }

  return filter;
}

// Refused either as a schema, when `schema` is set, or as the settings a schema's defaults make.
void refused(std::string_view json, const char *expected, bool schema = false) {
  Filter filter;
  filter.setDefault(LogLevel::kError);
  std::string error;

  if (schema ? desktop::logger::readConfiguration(json, filter, error)
             : desktop::logger::readSettings(boost::json::parse(json).as_object(), filter, error)) {
    std::fprintf(stderr, "An invalid configuration was accepted: %.*s\n",
                 static_cast<int>(json.size()), json.data());
    ++failures;
    return;
  }

  if (error.find(expected) == std::string::npos) {
    std::fprintf(stderr, "A configuration failed with \"%s\", expecting \"%s\".\n", error.c_str(),
                 expected);
    ++failures;
  }

  // What a refused file must not do is take effect halfway. The filter is what it was.
  check(filter.defaultLevel() == LogLevel::kError, "A refused configuration was partly applied.");
}
} // namespace

int main() {
  // A filter nobody configured keeps a working boot and drops the rest.
  Filter bare;
  check(bare.defaultLevel() == LogLevel::kInfo, "The default level is not info.");
  check(bare.keeps(LogLevel::kInfo, "Anything"), "Info is not kept by default.");
  check(bare.keeps(LogLevel::kFatal, "Anything"), "Fatal is not kept by default.");
  check(!bare.keeps(LogLevel::kDebug, "Anything"), "Debug is kept by default.");
  check(!bare.keeps(LogLevel::kTrace, "Anything"), "Trace is kept by default.");

  // A tag with an override is the only tag it applies to.
  Filter tagged;
  tagged.setDefault(LogLevel::kWarning);
  tagged.set("VirtioBlock", LogLevel::kTrace);
  check(tagged.keeps(LogLevel::kTrace, "VirtioBlock"), "An override did not lower its own tag.");
  check(!tagged.keeps(LogLevel::kInfo, "Vfs"), "An override applied to another tag.");
  check(tagged.keeps(LogLevel::kError, "Vfs"), "The default refused a level above it.");

  // Setting a tag twice replaces it. A second entry would be one the first hides, which is a filter
  // that ignores the last thing somebody wrote.
  tagged.set("VirtioBlock", LogLevel::kFatal);
  check(tagged.levelFor("VirtioBlock") == LogLevel::kFatal, "An override was not replaced.");

  // Clearing an override hands the tag back to the default, and clearing one that is not there
  // says so.
  check(tagged.clear("VirtioBlock") && (tagged.levelFor("VirtioBlock") == LogLevel::kWarning),
        "A cleared override still applied.");
  check(!tagged.clear("VirtioBlock"), "Clearing a tag with no override reported one.");
  check(tagged.overrides().empty(), "A cleared override was still listed.");

  // Published levels: each tag gets one slot, filled from the filter when assigned and rewritten
  // when it changes. Slot 0 keeps everything, for a tag asking once the slots are gone.
  uint8_t slots[4] = {0xff, 0xff, 0xff, 0xff};
  using desktop::logger::Published;
  Published published(slots, sizeof(slots));
  Filter live;
  live.setDefault(LogLevel::kWarning);
  live.set("Vfs", LogLevel::kDebug);
  check(slots[0] == static_cast<uint8_t>(LogLevel::kTrace), "Slot 0 does not keep everything.");
  auto vfs = published.slotFor("Vfs", live);
  auto loader = published.slotFor("Loader", live);
  check((vfs == 1) && (loader == 2), "Slots were not assigned in order from 1.");
  check(published.slotFor("Vfs", live) == vfs, "A tag asking again got a second slot.");
  check((slots[vfs] == static_cast<uint8_t>(LogLevel::kDebug)) &&
            (slots[loader] == static_cast<uint8_t>(LogLevel::kWarning)),
        "An assigned slot was not filled from the filter.");

  live.setDefault(LogLevel::kError);
  live.clear("Vfs");
  live.set("Loader", LogLevel::kTrace);
  published.update(live);
  check((slots[vfs] == static_cast<uint8_t>(LogLevel::kError)) &&
            (slots[loader] == static_cast<uint8_t>(LogLevel::kTrace)),
        "A changed filter was not published.");

  check(published.slotFor("Acpi", live) == 3, "The last slot was not assigned.");
  check(published.slotFor("Power", live) == 0, "A tag past the last slot was not given slot 0.");
  check(slots[0] == static_cast<uint8_t>(LogLevel::kTrace), "Slot 0 was overwritten.");

  // Every level round-trips through the name it is written as.
  for (auto level : {LogLevel::kTrace, LogLevel::kDebug, LogLevel::kInfo, LogLevel::kWarning,
                     LogLevel::kError, LogLevel::kFatal}) {
    LogLevel back = LogLevel::kInfo;
    auto name = desktop::base::logLevelName(level);
    check(desktop::base::logParseLevel(name, std::strlen(name), back) && (back == level),
          "A level did not survive being named and read back.");
  }

  // Case does not matter, and the two spellings people actually write are both accepted.
  LogLevel parsed = LogLevel::kInfo;
  auto reads = [&](const char *name) {
    return desktop::base::logParseLevel(name, std::strlen(name), parsed);
  };
  check(reads("WARNING") && (parsed == LogLevel::kWarning), "An upper case level was refused.");
  check(reads("warn") && (parsed == LogLevel::kWarning), "\"warn\" was refused.");
  check(reads("Err") && (parsed == LogLevel::kError), "\"Err\" was refused.");
  check(!reads("chatty"), "A level that does not exist was accepted.");
  check(!reads(""), "An empty name was read as a level.");
  check(!reads("info "), "A name with a space after it was accepted.");

  // What a command line asks for, over what a file said. The two are one syntax and this is the
  // half a person types; see logWalkSpecification.
  Filter specified;
  std::vector<std::string> ignored;
  desktop::logger::applySpecification("debug,Vfs=trace,Loader=chatty,,", specified, ignored);
  check(specified.defaultLevel() == LogLevel::kDebug, "A specification's default was not applied.");
  check(specified.levelFor("Vfs") == LogLevel::kTrace,
        "A specification's override was not applied.");
  check(specified.levelFor("Loader") == LogLevel::kDebug,
        "An override naming no level changed a tag.");
  check((ignored.size() == 1) && (ignored[0] == "Loader=chatty"),
        "The item that named no level was not reported.");

  // Over rather than instead of: what the specification does not mention, the file keeps.
  Filter over = accepted(R"({"level": "error", "tags": {"Vfs": "trace"}})");
  ignored.clear();
  desktop::logger::applySpecification("warn", over, ignored);
  check(over.defaultLevel() == LogLevel::kWarning, "A specification did not replace the default.");
  check(over.levelFor("Vfs") == LogLevel::kTrace, "A specification dropped the file's override.");
  check(ignored.empty(), "A specification that reads was reported as not reading.");

  // Nothing at all, which is every program the environment says nothing to.
  ignored.clear();
  Filter untouched;
  desktop::logger::applySpecification(nullptr, untouched, ignored);
  check(untouched.defaultLevel() == LogLevel::kInfo, "An absent specification changed the filter.");
  check(ignored.empty(), "An absent specification reported an item.");

  // Settings, read.
  auto configured = accepted(R"({"level": "error", "tags": {"Vfs": "trace", "Loader": "warn"}})");
  check(configured.defaultLevel() == LogLevel::kError, "The default level was not read.");
  check(configured.levelFor("Vfs") == LogLevel::kTrace, "A tag override was not read.");
  check(configured.levelFor("Loader") == LogLevel::kWarning, "A second tag override was not read.");
  check(configured.levelFor("Somebody") == LogLevel::kError, "An unnamed tag lost the default.");

  // An empty object is settings that say nothing, which is not the same as broken ones.
  check(accepted("{}").defaultLevel() == LogLevel::kInfo,
        "An empty configuration changed the default.");

  // Keys nobody knows are ignored, so that a schema written for a later build still works in this
  // one.
  check(accepted(R"({"level": "debug", "targets": ["serial"]})").defaultLevel() == LogLevel::kDebug,
        "An unknown key stopped the rest being read.");

  // The schema the Logger reads out of the boot archive, whose defaults are the settings.
  Filter schema;
  std::string error;
  check(desktop::logger::readConfiguration(
            R"({"readOnly": true, "properties": {"level": {"type": "string", "default": "debug"},
                "tags": {"type": "object", "default": {"Vfs": "error"}}}})",
            schema, error) &&
            (schema.defaultLevel() == LogLevel::kDebug) &&
            (schema.levelFor("Vfs") == LogLevel::kError),
        "The schema's defaults were not read as settings.");

  // And the mistakes, each of which says which one it was.
  refused("not json at all", "not JSON", true);
  refused("[1, 2]", "not marked read only", true);
  refused(R"({"properties": {"level": {"default": "debug"}}})", "not marked read only", true);
  refused(R"({"readOnly": true, "properties": {"level": {"default": "chatty"}}})",
          "not a level name", true);
  refused(R"({"level": 3})", "not a string");
  refused(R"({"level": "chatty"})", "not a level name");
  refused(R"({"tags": "everything"})", "not an object");
  refused(R"({"tags": {"Vfs": "chatty"}})", "Vfs");

  return failures;
}

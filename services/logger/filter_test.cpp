/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Log filter tests
 **********************************************************/
#include "filter.h"

#include <cstdio>
#include <string>
#include <string_view>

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

// A configuration that should be read, and the filter it should produce.
Filter accepted(std::string_view json) {
  Filter filter;
  std::string error;

  if (!desktop::logger::readConfiguration(json, filter, error)) {
    std::fprintf(stderr, "A valid configuration was refused: %s.\n", error.c_str());
    ++failures;
  }

  return filter;
}

void refused(std::string_view json, const char *expected) {
  Filter filter;
  filter.setDefault(LogLevel::kError);
  std::string error;

  if (desktop::logger::readConfiguration(json, filter, error)) {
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

  // Every level round-trips through the name it is written as.
  for (auto level : {LogLevel::kTrace, LogLevel::kDebug, LogLevel::kInfo, LogLevel::kWarning,
                     LogLevel::kError, LogLevel::kFatal}) {
    LogLevel back = LogLevel::kInfo;
    check(Filter::parseLevel(Filter::nameOf(level), back) && (back == level),
          "A level did not survive being named and read back.");
  }

  // Case does not matter, and the two spellings people actually write are both accepted.
  LogLevel parsed = LogLevel::kInfo;
  check(Filter::parseLevel("WARNING", parsed) && (parsed == LogLevel::kWarning),
        "An upper case level was refused.");
  check(Filter::parseLevel("warn", parsed) && (parsed == LogLevel::kWarning),
        "\"warn\" was refused.");
  check(Filter::parseLevel("Err", parsed) && (parsed == LogLevel::kError), "\"Err\" was refused.");
  check(!Filter::parseLevel("chatty", parsed), "A level that does not exist was accepted.");

  // A configuration file, read.
  auto configured = accepted(R"({"level": "error", "tags": {"Vfs": "trace", "Loader": "warn"}})");
  check(configured.defaultLevel() == LogLevel::kError, "The default level was not read.");
  check(configured.levelFor("Vfs") == LogLevel::kTrace, "A tag override was not read.");
  check(configured.levelFor("Loader") == LogLevel::kWarning, "A second tag override was not read.");
  check(configured.levelFor("Somebody") == LogLevel::kError, "An unnamed tag lost the default.");

  // An empty object is a configuration that says nothing, which is not the same as a broken one.
  check(accepted("{}").defaultLevel() == LogLevel::kInfo,
        "An empty configuration changed the default.");

  // Keys nobody knows are ignored, so that a file written for a later build still works in this
  // one.
  check(accepted(R"({"level": "debug", "targets": ["serial"]})").defaultLevel() == LogLevel::kDebug,
        "An unknown key stopped the rest being read.");

  // And the mistakes, each of which says which one it was.
  refused("not json at all", "not JSON");
  refused("[1, 2]", "not an object");
  refused(R"({"level": 3})", "not a string");
  refused(R"({"level": "chatty"})", "not a level name");
  refused(R"({"tags": "everything"})", "not an object");
  refused(R"({"tags": {"Vfs": "chatty"}})", "Vfs");

  return failures;
}

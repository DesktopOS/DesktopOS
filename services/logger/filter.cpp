/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Log filtering
 *   Desktop Logger
 **********************************************************/
#include "filter.h"

#include <algorithm>
#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <exception>

namespace desktop::logger {
namespace {

// The six names, in the enumeration's order, so that indexing by level and searching by name are
// the same table.
constexpr const char *kNames[] = {"trace", "debug", "info", "warning", "error", "fatal"};

char lower(char c) { return ((c >= 'A') && (c <= 'Z')) ? static_cast<char>(c - 'A' + 'a') : c; }

bool equalsIgnoringCase(std::string_view left, std::string_view right) {
  return (left.size() == right.size()) &&
         std::equal(left.begin(), left.end(), right.begin(),
                    [](char a, char b) { return lower(a) == lower(b); });
}
} // namespace

const char *Filter::nameOf(LogLevel level) {
  auto index = static_cast<size_t>(level);
  return (index < std::size(kNames)) ? kNames[index] : "?";
}

bool Filter::parseLevel(std::string_view name, LogLevel &level) {
  for (size_t i = 0; i < std::size(kNames); ++i) {
    if (equalsIgnoringCase(name, kNames[i])) {
      level = static_cast<LogLevel>(i);
      return true;
    }
  }

  // The two spellings that are one level. "warn" is what people write and "warning" is what the
  // enumeration is called, and refusing either would be refusing a file somebody sensibly wrote.
  if (equalsIgnoringCase(name, "warn")) {
    level = LogLevel::kWarning;
    return true;
  }

  if (equalsIgnoringCase(name, "err")) {
    level = LogLevel::kError;
    return true;
  }

  return false;
}

void Filter::set(std::string_view tag, LogLevel level) {
  for (auto &entry : overrides_) {
    if (entry.tag == tag) {
      entry.level = level;
      return;
    }
  }

  overrides_.push_back({std::string(tag), level});
}

LogLevel Filter::levelFor(std::string_view tag) const {
  for (const auto &entry : overrides_) {
    if (entry.tag == tag) {
      return entry.level;
    }
  }

  return default_;
}

bool readConfiguration(std::string_view json, Filter &filter, std::string &error) {
  // The parse throws on anything malformed, which is every way a file can fail to be JSON at all.
  boost::json::value parsed;
  try {
    parsed = boost::json::parse(boost::json::string_view(json.data(), json.size()));
  } catch (const std::exception &thrown) {
    error = std::string("the configuration is not JSON: ") + thrown.what();
    return false;
  }

  const auto *object = parsed.if_object();
  if (!object) {
    error = "the configuration is not an object";
    return false;
  }

  // Built beside the caller's and swapped in at the end, so that a file with a mistake halfway
  // through leaves the filter as it was rather than half applied.
  Filter built;

  if (const auto *level = object->if_contains("level")) {
    const auto *name = level->if_string();
    if (!name) {
      error = "\"level\" is not a string";
      return false;
    }

    LogLevel parsedLevel = LogLevel::kInfo;
    if (!Filter::parseLevel(std::string_view(name->data(), name->size()), parsedLevel)) {
      error = "\"level\" is not a level name: " + std::string(name->c_str());
      return false;
    }

    built.setDefault(parsedLevel);
  }

  if (const auto *tags = object->if_contains("tags")) {
    const auto *entries = tags->if_object();
    if (!entries) {
      error = "\"tags\" is not an object";
      return false;
    }

    for (const auto &entry : *entries) {
      const auto *name = entry.value().if_string();
      if (!name) {
        error = "the level for \"" + std::string(entry.key()) + "\" is not a string";
        return false;
      }

      LogLevel parsedLevel = LogLevel::kInfo;
      if (!Filter::parseLevel(std::string_view(name->data(), name->size()), parsedLevel)) {
        error = "the level for \"" + std::string(entry.key()) +
                "\" is not a level name: " + std::string(name->c_str());
        return false;
      }

      built.set(std::string_view(entry.key().data(), entry.key().size()), parsedLevel);
    }
  }

  filter = std::move(built);
  return true;
}
} // namespace desktop::logger

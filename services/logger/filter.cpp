/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Log filtering
 *   Desktop Logger
 **********************************************************/
#include "filter.h"

#include <boost/json/value.hpp>
#include <settings/archived.h>

namespace desktop::logger {

void applySpecification(const char *specification, Filter &filter,
                        std::vector<std::string> &ignored) {
  base::logWalkSpecification(
      specification,
      [&](const char *tag, size_t length, LogLevel level) {
        if (tag) {
          filter.set(std::string_view(tag, length), level);
        } else {
          filter.setDefault(level);
        }
      },
      [&](const char *text, size_t length) { ignored.emplace_back(text, length); });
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

bool Filter::clear(std::string_view tag) {
  for (auto entry = overrides_.begin(); entry != overrides_.end(); ++entry) {
    if (entry->tag == tag) {
      overrides_.erase(entry);
      return true;
    }
  }

  return false;
}

LogLevel Filter::levelFor(std::string_view tag) const {
  for (const auto &entry : overrides_) {
    if (entry.tag == tag) {
      return entry.level;
    }
  }

  return default_;
}

Published::Published(uint8_t *slots, size_t count) : slots_(slots), count_(count) {
  if (count_) {
    store(0, LogLevel::kTrace);
  }
}

uint32_t Published::slotFor(std::string_view tag, const Filter &filter) {
  for (size_t at = 0; at < tags_.size(); ++at) {
    if (tags_[at] == tag) {
      return static_cast<uint32_t>(at + 1);
    }
  }

  if (tags_.size() + 1 >= count_) {
    return 0;
  }

  tags_.emplace_back(tag);
  auto slot = tags_.size();
  store(slot, filter.levelFor(tag));
  return static_cast<uint32_t>(slot);
}

void Published::update(const Filter &filter) {
  for (size_t at = 0; at < tags_.size(); ++at) {
    store(at + 1, filter.levelFor(tags_[at]));
  }
}

void Published::store(size_t slot, LogLevel level) {
  __atomic_store_n(&slots_[slot], static_cast<uint8_t>(level), __ATOMIC_RELAXED);
}

bool readSettings(const boost::json::object &settings, Filter &filter, std::string &error) {
  // Built beside the caller's and swapped in at the end, so that a mistake halfway through leaves
  // the filter as it was rather than half applied.
  Filter built;

  if (const auto *level = settings.if_contains("level")) {
    const auto *name = level->if_string();
    if (!name) {
      error = "\"level\" is not a string";
      return false;
    }

    LogLevel parsedLevel = LogLevel::kInfo;
    if (!base::logParseLevel(name->data(), name->size(), parsedLevel)) {
      error = "\"level\" is not a level name: " + std::string(name->c_str());
      return false;
    }

    built.setDefault(parsedLevel);
  }

  if (const auto *tags = settings.if_contains("tags")) {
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
      if (!base::logParseLevel(name->data(), name->size(), parsedLevel)) {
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

bool readConfiguration(std::string_view schema, Filter &filter, std::string &error) {
  boost::json::object settings;
  return settings::archived::defaults(schema, settings, error) &&
         readSettings(settings, filter, error);
}
} // namespace desktop::logger

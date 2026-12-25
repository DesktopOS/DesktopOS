/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   How programs come back to their windows
 *   Desktop Policy Service
 **********************************************************/
#include "restores.h"

#include <algorithm>
#include <cstdint>
#include <optional>

namespace desktop::policy {
namespace {
using settings::Value;

// The file's line or column, zero where it has none, or nothing for one that is not a place.
std::optional<uint32_t> placeOf(const Value &file, std::string_view key) {
  const auto *value = file.find(key);
  if (!value) {
    return 0;
  }
  if (!value->isInteger() || (value->asInteger() < 0) || (value->asInteger() > UINT32_MAX)) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(value->asInteger());
}

std::optional<Restores::Kept> keptOf(const Value &entry) {
  if (!entry.isObject()) {
    return std::nullopt;
  }
  Restores::Kept kept;
  auto text = [&entry](std::string_view key, std::string &into) {
    const auto *value = entry.find(key);
    if (value && value->isString()) {
      into = value->asString();
    }
    return !value || value->isString();
  };
  if (!text("application", kept.application) || kept.application.empty() ||
      !text("id", kept.restore.id) || !text("url", kept.restore.url)) {
    return std::nullopt;
  }
  if (const auto *arguments = entry.find("arguments")) {
    if (!arguments->isArray()) {
      return std::nullopt;
    }
    for (const auto &argument : arguments->asArray()) {
      if (!argument.isString()) {
        return std::nullopt;
      }
      kept.restore.arguments.push_back(argument.asString());
    }
  }
  if (const auto *files = entry.find("files")) {
    if (!files->isArray()) {
      return std::nullopt;
    }
    for (const auto &file : files->asArray()) {
      const auto *path = file.isObject() ? file.find("path") : nullptr;
      if (!path || !path->isString()) {
        return std::nullopt;
      }
      auto line = placeOf(file, "line"), column = placeOf(file, "column");
      if (!line || !column) {
        return std::nullopt;
      }
      kept.restore.files.push_back({path->asString(), *line, *column});
    }
  }
  if (!window::acceptable(kept.restore)) {
    return std::nullopt;
  }
  return kept;
}
} // namespace

bool Restores::load(const Value &value) {
  kept_.clear();
  const auto *list = value.isObject() ? value.find("windows") : nullptr;
  if (!list || !list->isArray()) {
    return false;
  }
  for (const auto &entry : list->asArray()) {
    if (auto kept = keptOf(entry)) {
      (void)keep(std::move(kept->application), std::move(kept->restore));
    }
  }
  return true;
}

Value Restores::save() const {
  Value::Array list;
  for (const auto &[application, restore] : kept_) {
    Value::Object entry{{"application", Value(application)}, {"id", Value(restore.id)}};
    if (!restore.arguments.empty()) {
      Value::Array arguments;
      for (const auto &argument : restore.arguments) {
        arguments.emplace_back(argument);
      }
      entry.emplace_back("arguments", Value(std::move(arguments)));
    }
    if (!restore.files.empty()) {
      Value::Array files;
      for (const auto &file : restore.files) {
        Value::Object saved{{"path", Value(file.path)}};
        if (file.line) {
          saved.emplace_back("line", Value(static_cast<int64_t>(file.line)));
        }
        if (file.column) {
          saved.emplace_back("column", Value(static_cast<int64_t>(file.column)));
        }
        files.push_back(Value(std::move(saved)));
      }
      entry.emplace_back("files", Value(std::move(files)));
    }
    if (!restore.url.empty()) {
      entry.emplace_back("url", Value(restore.url));
    }
    list.push_back(Value(std::move(entry)));
  }
  return Value(Value::Object{{"windows", Value(std::move(list))}});
}

bool Restores::keep(std::string application, window::Restore restore) {
  auto found = std::ranges::find_if(kept_, [&](const Kept &kept) {
    return (kept.application == application) && (kept.restore.id == restore.id);
  });
  if (found != kept_.end()) {
    if (found->restore == restore) {
      return false;
    }
    found->restore = std::move(restore);
    return true;
  }
  if (std::ranges::count(kept_, application, &Kept::application) >=
      static_cast<std::ptrdiff_t>(kPerApplication)) {
    kept_.erase(std::ranges::find(kept_, application, &Kept::application));
  }
  kept_.push_back({std::move(application), std::move(restore)});
  return true;
}

bool Restores::forget(std::string_view application, std::string_view id) {
  return std::erase_if(kept_, [&](const Kept &kept) {
           return (kept.application == application) && (kept.restore.id == id);
         }) != 0;
}

bool Restores::retain(const std::vector<std::pair<std::string, std::string>> &named) {
  return std::erase_if(kept_, [&](const Kept &kept) {
           return std::ranges::none_of(named, [&](const auto &window) {
             return (kept.application == window.first) && (kept.restore.id == window.second);
           });
         }) != 0;
}

const window::Restore *Restores::find(std::string_view application, std::string_view id) const {
  auto found = std::ranges::find_if(kept_, [&](const Kept &kept) {
    return (kept.application == application) && (kept.restore.id == id);
  });
  return (found == kept_.end()) ? nullptr : &found->restore;
}

std::vector<std::string> Restores::ids(std::string_view application) const {
  std::vector<std::string> ids;
  for (const auto &kept : kept_) {
    if (kept.application == application) {
      ids.push_back(kept.restore.id);
    }
  }
  return ids;
}
} // namespace desktop::policy

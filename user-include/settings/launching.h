/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Applications hidden from the launcher
 *   Desktop Settings Library
 **********************************************************/
#pragma once
#include <algorithm>
#include <settings/store.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The applications a person hid from the launcher, kept in the system.launcher settings domain by
// the identity of their launch entries (applications::Entry::identity), which the Shell and the
// Settings window's Launcher page write. The choice is apart from the entry, so an application that
// keeps its entry again, as Linux does for each of its own whenever it starts, does not undo it.
// Header-only. See apps/shell/launcher.md#hidden-applications.
namespace desktop::settings::launching {

inline constexpr std::string_view kDomain = "system.launcher";
inline constexpr std::string_view kHidden = "hidden";

// The entries hidden, by identity; none without a store.
inline std::vector<std::string> hidden(const Store *store) {
  std::vector<std::string> entries;
  const auto *value = store ? store->get(kHidden) : nullptr;
  if (value && value->isArray()) {
    for (const auto &each : value->asArray()) {
      if (each.isString()) {
        entries.push_back(each.asString());
      }
    }
  }
  return entries;
}

// Shows or hides the entry `identity` names, leaving the rest as they are, in `store`, which the
// caller saves. False, with `error` saying why, if the store refuses it.
inline bool show(Store &store, std::string_view identity, bool shown, Diagnostic &error) {
  auto entries = hidden(&store);
  std::erase(entries, identity);
  if (!shown) {
    entries.emplace_back(identity);
  }
  Value::Array list;
  for (auto &entry : entries) {
    list.emplace_back(std::move(entry));
  }
  return store.set(kHidden, Value(std::move(list)), error);
}
} // namespace desktop::settings::launching

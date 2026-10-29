/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Opening choices
 *   Desktop Settings Library
 **********************************************************/
#pragma once
#include <settings/path.h>
#include <settings/registry.h>
#include <settings/store.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The applications a person chose to open files of a type and URLs of a scheme, kept in the
// system.opening settings domain, which the Open service reads as it chooses and the Files
// application writes. Header-only. See services/open.md#handlers.
namespace desktop::settings::opening {

inline constexpr std::string_view kDomain = "system.opening";

// The maps the choices are kept in, keyed by media type and by URL scheme.
inline constexpr std::string_view kTypes = "types";
inline constexpr std::string_view kSchemes = "schemes";

// Each map's choices, as written: what is chosen for, and the application's identity.
struct Choices {
  std::vector<std::pair<std::string, std::string>> types;
  std::vector<std::pair<std::string, std::string>> schemes;

  // The application chosen in `map`, kTypes or kSchemes, for `key`, or null.
  const std::string *find(std::string_view map, std::string_view key) const {
    for (const auto &[chosen, application] : (map == kTypes) ? types : schemes) {
      if (chosen == key) {
        return &application;
      }
    }
    return nullptr;
  }
};

// Reads the choices. False, with `error` saying why, if the domain will not open; `choices` is
// then empty, as it is when the person has chosen nothing.
inline bool read(Choices &choices, std::string &error) {
  choices = Choices{};
  Diagnostic diagnostic;
  auto store = domain::open(Roots{}, kDomain, diagnostic);
  if (!store) {
    error = "the choices could not be read: " + diagnostic.format();
    return false;
  }
  // The schema has checked each member's type.
  for (auto [map, into] :
       {std::pair{kTypes, &choices.types}, std::pair{kSchemes, &choices.schemes}}) {
    const auto *value = store->get(map);
    if (!value || !value->isObject()) {
      continue;
    }
    for (const auto &[key, application] : value->asObject()) {
      into->emplace_back(key, application.asString());
    }
  }
  return true;
}

// Chooses `application` for `key` in `map`, kTypes or kSchemes, which only a program that may write
// the person's settings can do. False, with `error` saying why, if it could not be saved.
inline bool choose(std::string_view map, std::string_view key, std::string_view application,
                   std::string &error) {
  Diagnostic diagnostic;
  auto store = domain::open(Roots{}, kDomain, diagnostic);
  if (!store || !store->set(path::join(map, key), Value(std::string(application)), diagnostic) ||
      !store->save(diagnostic)) {
    error = diagnostic.format();
    return false;
  }
  return true;
}
} // namespace desktop::settings::opening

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
// application and the Settings window's Default Apps page write, and the plumbing rules, kept in
// system.plumbing. Header-only. See services/open.md#handlers and services/open.md#plumbing.
namespace desktop::settings::opening {

inline constexpr std::string_view kDomain = "system.opening";
inline constexpr std::string_view kPlumbingDomain = "system.plumbing";

// The maps the choices are kept in, keyed by media type and by URL scheme, and the plumbing rules,
// keyed by name.
inline constexpr std::string_view kTypes = "types";
inline constexpr std::string_view kSchemes = "schemes";
inline constexpr std::string_view kRules = "rules";

// A plumbing rule: a pattern, an ECMAScript regular expression that must match all of the text,
// and what it makes of the text, a URL or a file with a line and column, each written as a template
// that expand() fills in. See services/open.md#plumbing.
struct Rule {
  std::string name;
  std::string pattern;
  std::string url;
  std::string file;
  std::string line;
  std::string column;
};

// Each map's choices, as written: what is chosen for, and the application's identity, as
// applications/ranking.h takes them.
struct Choices {
  std::vector<std::pair<std::string, std::string>> types;
  std::vector<std::pair<std::string, std::string>> schemes;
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

// Reads the plumbing rules, in the order the layers give them, the system's first, leaving out and
// reporting in `problems` any that names both a URL and a file, or neither. False, with `error`
// saying why, if the domain will not open.
inline bool rules(std::vector<Rule> &rules, std::vector<std::string> &problems,
                  std::string &error) {
  rules.clear();
  Diagnostic diagnostic;
  auto store = domain::open(Roots{}, kPlumbingDomain, diagnostic);
  if (!store) {
    error = "the rules could not be read: " + diagnostic.format();
    return false;
  }
  const auto *value = store->get(kRules);
  if (!value || !value->isObject()) {
    return true;
  }
  // The schema has checked each member's type.
  for (const auto &[name, written] : value->asObject()) {
    Rule rule;
    rule.name = name;
    for (const auto &[key, member] : written.asObject()) {
      auto &into = (key == "pattern") ? rule.pattern
                   : (key == "url")   ? rule.url
                   : (key == "file")  ? rule.file
                   : (key == "line")  ? rule.line
                                      : rule.column;
      into = member.asString();
    }
    if (rule.url.empty() == rule.file.empty()) {
      problems.push_back("the plumbing rule " + name + " makes neither a URL nor a file, or both");
      continue;
    }
    rules.push_back(std::move(rule));
  }
  return true;
}

// `written` with `$0` to `$9` replaced by what `captures` holds at that index, or nothing past
// them, and `$$` by a dollar sign. Any other `$` stays as it is.
inline std::string expand(std::string_view written, const std::vector<std::string> &captures) {
  std::string expanded;
  for (size_t index = 0; index < written.size(); ++index) {
    auto next = (index + 1 < written.size()) ? written[index + 1] : '\0';
    if ((written[index] == '$') && (next == '$')) {
      expanded.push_back('$');
      ++index;
    } else if ((written[index] == '$') && (next >= '0') && (next <= '9')) {
      auto group = static_cast<size_t>(next - '0');
      if (group < captures.size()) {
        expanded += captures[group];
      }
      ++index;
    } else {
      expanded.push_back(written[index]);
    }
  }
  return expanded;
}

// Chooses each application of `chosen` for what it is paired with in `map`, kTypes or kSchemes, and
// forgets the choice for each of `forgotten`, so that the system chooses again, saving them
// together. Only a program that may write the person's settings can. False, with `error` saying
// why, if they could not be saved.
inline bool change(std::string_view map,
                   const std::vector<std::pair<std::string, std::string>> &chosen,
                   const std::vector<std::string> &forgotten, std::string &error) {
  Diagnostic diagnostic;
  auto store = domain::open(Roots{}, kDomain, diagnostic);
  auto changed = store != nullptr;
  for (const auto &[key, application] : chosen) {
    changed = changed && store->set(path::join(map, key), Value(application), diagnostic);
  }
  for (const auto &key : forgotten) {
    changed = changed && store->reset(path::join(map, key), diagnostic);
  }
  if (!changed || !store->save(diagnostic)) {
    error = diagnostic.format();
    return false;
  }
  return true;
}

// Chooses `application` for `key` in `map`, as change() does.
inline bool choose(std::string_view map, std::string_view key, std::string_view application,
                   std::string &error) {
  return change(map, {{std::string(key), std::string(application)}}, {}, error);
}
} // namespace desktop::settings::opening

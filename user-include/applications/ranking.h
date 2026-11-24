/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Choosing an application
 **********************************************************/
#pragma once
#include <algorithm>
#include <applications/catalog.h>
#include <applications/types.h>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The order the Open service chooses among the installed applications that open files of some
// types or URLs of a scheme, which the Settings window's Default Apps page shows too, so both
// follow the one rule. Header-only. See services/open.md#choosing-an-application.
namespace desktop::applications {

// An installed application that opens what was asked about, and whether the person chose it.
struct Ranked {
  const Handler *handler = nullptr;
  bool chosen = false;
};

// The person's choices: what each was made for, a media type or a URL scheme, and the identity of
// the application chosen (Handler::application), as settings/opening.h reads them.
using Chosen = std::vector<std::pair<std::string, std::string>>;

// The application chosen for `key`, or null.
inline const std::string *chosenFor(const Chosen &chosen, std::string_view key) {
  for (const auto &[made, application] : chosen) {
    if (made == key) {
      return &application;
    }
  }
  return nullptr;
}

// Whether `handler` opens files of `type`: it declares the type or one the type conforms to.
inline bool opens(const Handler &handler, const Types &registry, std::string_view type) {
  return std::ranges::any_of(handler.types, [&](const std::string &declared) {
    return registry.conforms(type, declared);
  });
}

// The installed applications that open URLs of `scheme`, first the one the person chose for it,
// then the system's before bundles, then by name. See services/open.md#plumbing.
inline std::vector<Ranked> rankScheme(std::span<const Handler> handlers, const Chosen &chosen,
                                      std::string_view scheme) {
  std::vector<Ranked> ranked;
  for (const auto &handler : handlers) {
    if (std::ranges::contains(handler.schemes, scheme)) {
      ranked.push_back({&handler, false});
    }
  }
  std::ranges::stable_sort(ranked, [](const Ranked &left, const Ranked &right) {
    return left.handler->bundle.empty() && !right.handler->bundle.empty();
  });
  if (const auto *application = chosenFor(chosen, scheme)) {
    auto found = std::ranges::find_if(ranked, [&](const Ranked &candidate) {
      return candidate.handler->application() == *application;
    });
    if (found != ranked.end()) {
      found->chosen = true;
      std::rotate(ranked.begin(), found, found + 1);
    }
  }
  return ranked;
}

// The installed applications that open files of every one of `types`, first the one the person
// chose or the system would choose, then the rest in order of how particularly they open them, the
// system's before bundles, then by name. See services/open.md#choosing-an-application.
inline std::vector<Ranked> rank(std::span<const Handler> handlers, const Types &registry,
                                const Chosen &chosen, const std::vector<std::string> &types) {
  std::vector<Ranked> ranked;
  if (types.empty()) {
    return ranked;
  }
  auto lineage = registry.lineage(registry.common(types));
  // How particularly a handler opens them: the nearest type of their lineage it declares.
  auto nearness = [&](const Handler &handler) {
    for (size_t level = 0; level < lineage.size(); ++level) {
      if (std::ranges::contains(handler.types, lineage[level])) {
        return level;
      }
    }
    return lineage.size();
  };
  for (const auto &handler : handlers) {
    if (std::ranges::all_of(
            types, [&](const std::string &type) { return opens(handler, registry, type); })) {
      ranked.push_back({&handler, false});
    }
  }
  std::ranges::stable_sort(ranked, [&](const Ranked &left, const Ranked &right) {
    auto first = nearness(*left.handler);
    auto second = nearness(*right.handler);
    if (first != second) {
      return first < second;
    }
    return left.handler->bundle.empty() && !right.handler->bundle.empty();
  });

  // The first is the one chosen for the nearest type that has a choice of an application here, or
  // the nearest that some application opens in particular, whichever comes first.
  for (size_t level = 0; level < lineage.size(); ++level) {
    if (const auto *application = chosenFor(chosen, lineage[level])) {
      auto found = std::ranges::find_if(ranked, [&](const Ranked &candidate) {
        return candidate.handler->application() == *application;
      });
      if (found != ranked.end()) {
        found->chosen = true;
        std::rotate(ranked.begin(), found, found + 1);
        break;
      }
    }
    if (!ranked.empty() && (nearness(*ranked.front().handler) == level)) {
      break;
    }
  }
  return ranked;
}
} // namespace desktop::applications

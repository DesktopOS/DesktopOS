/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Files given to programs
 *   Desktop Policy Service
 **********************************************************/
#include "grants.h"

#include <algorithm>
#include <filesystem/view.h>
#include <utility>

namespace desktop::policy {
namespace {

// Where bundles are installed. See library/loader.md#installed-bundles.
constexpr std::string_view kInstalledBundles = "/User/Apps";
} // namespace

bool keptFor(std::string_view application) {
  namespace view = filesystem::view;
  if (application.empty()) {
    return false;
  }
  if (!application.starts_with('/')) {
    return true;
  }
  return view::checkPath(application) &&
         (view::components(application).size() > view::components(kInstalledBundles).size() + 1) &&
         view::holds(kInstalledBundles, application);
}

bool Grants::load(const settings::Value &value) {
  grants_.clear();
  const auto *list = value.isObject() ? value.find("grants") : nullptr;
  if (!list || !list->isArray()) {
    return false;
  }

  for (const auto &entry : list->asArray()) {
    if (!entry.isObject()) {
      continue;
    }
    const auto *application = entry.find("application");
    const auto *path = entry.find("path");
    const auto *write = entry.find("write");
    const auto *token = entry.find("token");
    const auto *used = entry.find("used");
    if (!application || !application->isString() || application->asString().empty() || !path ||
        !path->isString() || !filesystem::view::checkPath(path->asString()) || !write ||
        !write->isBoolean() || !token || !token->isString() || token->asString().empty() || !used ||
        !used->isInteger()) {
      continue;
    }
    grants_.push_back({application->asString(), path->asString(), write->asBoolean(),
                       token->asString(), used->asInteger()});
  }
  return true;
}

settings::Value Grants::save() const {
  settings::Value::Array list;
  for (const auto &grant : grants_) {
    list.emplace_back(settings::Value::Object{
        {"application", settings::Value(grant.application)},
        {"path", settings::Value(grant.path)},
        {"write", settings::Value(grant.write)},
        {"token", settings::Value(grant.token)},
        {"used", settings::Value(grant.used)},
    });
  }
  return settings::Value(settings::Value::Object{{"grants", settings::Value(std::move(list))}});
}

const Grant &Grants::add(std::string application, std::string path, bool write, std::string token,
                         int64_t now) {
  for (auto &grant : grants_) {
    if ((grant.application == application) && filesystem::view::same(grant.path, path)) {
      grant.write = grant.write || write;
      grant.used = now;
      return grant;
    }
  }

  // Room for one more of this program's, made by dropping what it was given longest ago.
  auto held = std::ranges::count_if(
      grants_, [&](const Grant &grant) { return grant.application == application; });
  if (static_cast<size_t>(held) >= kPerApplication) {
    auto oldest = grants_.end();
    for (auto at = grants_.begin(); at != grants_.end(); ++at) {
      if ((at->application == application) &&
          ((oldest == grants_.end()) || (at->used < oldest->used))) {
        oldest = at;
      }
    }
    grants_.erase(oldest);
  }

  grants_.push_back({std::move(application), std::move(path), write, std::move(token), now});
  return grants_.back();
}

const Grant *Grants::use(std::string_view application, std::string_view token, int64_t now) {
  for (auto &grant : grants_) {
    if ((grant.application == application) && (grant.token == token)) {
      grant.used = now;
      return &grant;
    }
  }
  return nullptr;
}

bool Grants::forget(std::string_view application, std::string_view token) {
  return std::erase_if(grants_, [&](const Grant &grant) {
           return (grant.application == application) && (grant.token == token);
         }) != 0;
}
} // namespace desktop::policy

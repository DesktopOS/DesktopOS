/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Following the application catalog
 **********************************************************/
#include <applications/catalog.h>

#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/pathwatch.h>
#include <map>
#include <utility>

namespace desktop::applications {
namespace {

// How long a change is left before reading, so a bundle copied in or a manifest written in several
// steps is read once, after the last, as the settings watcher does.
constexpr uint64_t kSettle = 100000;

} // namespace

struct Watcher::State : std::enable_shared_from_this<State> {
  State(base::Executor &running, Catalog &following, std::function<void()> calling)
      : executor(running), catalog(following), changed(std::move(calling)) {}

  base::Executor &executor;
  Catalog &catalog;
  std::function<void()> changed;
  bool stopped = false;

  // Whether a read is already posted, so the reports of several watches make one read.
  bool pending = false;

  std::vector<std::string> logged;
  std::unique_ptr<vfs::PathWatch> apps;
  std::map<std::string, std::unique_ptr<vfs::PathWatch>> manifests;

  // Each watch reports once as it starts, so following a new bundle's manifest asks for a read
  // that finds nothing new; the catalog says whether anything changed.
  void schedule() {
    if (pending || stopped) {
      return;
    }
    pending = true;
    executor.post([weak = weak_from_this()] {
      if (auto state = weak.lock(); state && !state->stopped) {
        state->pending = false;
        state->read(true);
      }
    });
  }

  void read(bool notify) {
    auto different = catalog.read();
    log();
    follow();
    if (different && notify && changed) {
      changed();
    }
  }

  void log() {
    for (const auto &problem : catalog.problems()) {
      if (std::ranges::find(logged, problem) == logged.end()) {
        base::logWarning("%s", problem.c_str());
        logged.push_back(problem);
      }
    }
    std::erase_if(logged, [&](const std::string &problem) {
      return std::ranges::find(catalog.problems(), problem) == catalog.problems().end();
    });
  }

  // Follows the manifest of every bundle the last read found, and only those.
  void follow() {
    const auto &bundles = catalog.bundles();
    std::erase_if(manifests, [&](const auto &entry) {
      return std::ranges::find(bundles, entry.first) == bundles.end();
    });
    for (const auto &bundle : bundles) {
      if (!manifests.contains(bundle)) {
        manifests.emplace(
            bundle, std::make_unique<vfs::PathWatch>(
                        executor, bundle + "/Manifest.json", [this] { schedule(); }, kSettle));
      }
    }
  }
};

Watcher::Watcher(base::Executor &executor, Catalog &catalog, std::function<void()> changed)
    : state_(std::make_shared<State>(executor, catalog, std::move(changed))) {
  state_->read(false);
  auto *state = state_.get();
  state_->apps = std::make_unique<vfs::PathWatch>(
      executor, catalog.roots().user, [state] { state->schedule(); }, kSettle);
}

Watcher::~Watcher() {
  state_->stopped = true;
  state_->manifests.clear();
  state_->apps.reset();
}

} // namespace desktop::applications

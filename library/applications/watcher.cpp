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

  // The contents of Roots::user, for directories arriving, leaving and being renamed.
  std::unique_ptr<vfs::PathWatch> apps;

  // The entries programs keep for themselves, which the Policy service replaces whole.
  std::unique_ptr<vfs::PathWatch> kept;

  // For each directory there, its manifest and its program, which decide whether it is a bundle
  // and what it lists. Followed whether or not the last read found it a bundle, so one whose
  // program or manifest was missing for a moment is listed again when it returns.
  struct Followed {
    std::unique_ptr<vfs::PathWatch> manifest;
    std::unique_ptr<vfs::PathWatch> program;
  };
  std::map<std::string, Followed> directories;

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

  // Follows every directory the last read looked in, and only those. Each is followed by the two
  // names rather than by its whole contents, so writing a bundle's other files, as copying in a
  // large one does for a while, does not read the catalog again and again.
  void follow() {
    const auto &found = catalog.directories();
    std::erase_if(directories, [&](const auto &entry) {
      return std::ranges::find(found, entry.first) == found.end();
    });
    for (const auto &directory : found) {
      if (directories.contains(directory)) {
        continue;
      }
      auto name = directory.substr(directory.rfind('/') + 1);
      auto &followed = directories[directory];
      followed.manifest = std::make_unique<vfs::PathWatch>(
          executor, directory + "/Manifest.json", [this] { schedule(); }, kSettle);
      followed.program = std::make_unique<vfs::PathWatch>(
          executor, directory + '/' + name, [this] { schedule(); }, kSettle);
    }
  }
};

Watcher::Watcher(base::Executor &executor, Catalog &catalog, std::function<void()> changed)
    : state_(std::make_shared<State>(executor, catalog, std::move(changed))) {
  state_->read(false);
  auto *state = state_.get();
  state_->apps = std::make_unique<vfs::PathWatch>(
      executor, catalog.roots().user, [state] { state->schedule(); }, kSettle,
      vfs::PathWatch::Scope::kContents);
  state_->kept = std::make_unique<vfs::PathWatch>(
      executor, catalog.roots().kept + '/' + kKeptEntries, [state] { state->schedule(); }, kSettle);
}

Watcher::~Watcher() {
  state_->stopped = true;
  state_->directories.clear();
  state_->apps.reset();
  state_->kept.reset();
}

} // namespace desktop::applications

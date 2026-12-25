/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The file workspaces are kept in
 *   Desktop Core Program
 **********************************************************/
#include "workspace-file.h"
#include <base/log.h>
#include <settings/state.h>
#include <sys/stat.h>

namespace desktop::compositor {

WorkspaceFile::WorkspaceFile(base::Executor &executor, base::Worker &files, Save save,
                             Restore restore)
    : executor_(executor), files_(files), save_(std::move(save)), restore_(std::move(restore)) {
  // The namespace publishes /User once the user volume attaches, which can be after the compositor
  // starts. Following it calls back at the start and when it appears.
  user_ = std::make_unique<vfs::PathWatch>(executor_, "/User", [this] { load(); });
}

WorkspaceFile::~WorkspaceFile() = default;

void WorkspaceFile::load() {
  struct stat user = {};
  if (loading_ || loaded_ || ::stat("/User", &user) != 0 || !S_ISDIR(user.st_mode)) {
    return;
  }
  loading_ = true;
  executor_.spawn(read());
}

base::Task WorkspaceFile::read() {
  struct File {
    settings::Value saved;
    bool found = false;
  };
  auto file = co_await files_.run([] {
    File file;
    settings::Diagnostic error;
    bool missing = false;
    file.found = settings::state::read(path(), file.saved, missing, error);
    if (!file.found && !missing) {
      base::logWarning("The workspaces could not be read (%s). They will be replaced.",
                       error.format().c_str());
    }
    return file;
  });
  loaded_ = true;
  if (!file.found) {
    restore_(nullptr);
    changed();
    co_return;
  }
  written_ = file.saved;
  restore_(&file.saved);
}

void WorkspaceFile::changed() {
  if (!loaded_ || held_) {
    return;
  }

  try {
    if (!timer_.valid()) {
      timer_ = base::Timer::create();
    }
    // Arming again moves the deadline a waiting save is bound to.
    timer_.setAfter(std::chrono::microseconds(kSaveDelay),
                    std::chrono::microseconds(kSaveDelay / 10));
  } catch (const std::exception &thrown) {
    base::logWarning("Could not make the workspace timer (%s); saving now.", thrown.what());
    executor_.spawn(saveNow());
    return;
  }
  if (!waiting_) {
    waiting_ = true;
    executor_.spawn(saveLater());
  }
}

base::Async<bool> WorkspaceFile::hold() {
  if (!held_) {
    held_ = true;
    (void)co_await save();
  }

  // Nor is a write given earlier still under way, which save() does not wait for.
  co_return co_await files_.run([] {});
}

void WorkspaceFile::resume() { held_ = false; }

base::Task WorkspaceFile::saveLater() {
  auto status = co_await base::Awaitable(executor_, timer_.handle());
  waiting_ = false;
  if (status != SystemCallError::kSuccess) {
    base::logError("Waiting to save the workspaces failed with %ld.", static_cast<long>(status));
    co_return;
  }
  if (!held_) {
    (void)co_await save();
  }
}

base::Task WorkspaceFile::saveNow() { (void)co_await save(); }

base::Async<bool> WorkspaceFile::save() {
  if (!loaded_) {
    co_return false;
  }

  auto saving = save_();
  if (written_ && *written_ == saving) {
    co_return true;
  }
  written_ = saving;
  auto wrote = co_await files_.run([saving] {
    settings::Diagnostic error;
    auto wrote = settings::state::write(path(), saving, error);
    if (!wrote) {
      base::logWarning("The workspaces could not be saved: %s.", error.format().c_str());
    }
    return wrote;
  });
  if (!wrote) {
    written_.reset();
  }
  co_return wrote;
}
} // namespace desktop::compositor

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

WorkspaceFile::WorkspaceFile(base::Executor &executor, Save save, Restore restore)
    : executor_(executor), save_(std::move(save)), restore_(std::move(restore)) {
  // /User is a link the namespace publishes once the user volume attaches, which can be after the
  // compositor starts. Following it calls back at the start and when it appears.
  user_ = std::make_unique<vfs::PathWatch>(executor_, "/User", [this] { load(); });
}

WorkspaceFile::~WorkspaceFile() = default;

void WorkspaceFile::load() {
  struct stat user = {};
  if (loaded_ || ::stat("/User", &user) != 0 || !S_ISDIR(user.st_mode)) {
    return;
  }
  loaded_ = true;

  settings::Value saved;
  settings::Diagnostic error;
  bool missing = false;
  if (!settings::state::read(path(), saved, missing, error)) {
    if (!missing) {
      base::logWarning("The workspaces could not be read (%s). They will be replaced.",
                       error.format().c_str());
    }
    changed();
    return;
  }
  written_ = saved;
  restore_(saved);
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
    save();
    return;
  }
  if (!waiting_) {
    waiting_ = true;
    executor_.spawn(saveLater());
  }
}

void WorkspaceFile::hold() {
  if (!held_) {
    save();
    held_ = true;
  }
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
    save();
  }
}

void WorkspaceFile::save() {
  if (!loaded_) {
    return;
  }

  auto saving = save_();
  if (written_ && *written_ == saving) {
    return;
  }
  settings::Diagnostic error;
  if (!settings::state::write(path(), saving, error)) {
    base::logWarning("The workspaces could not be saved: %s.", error.format().c_str());
    return;
  }
  written_ = std::move(saving);
}
} // namespace desktop::compositor

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The file workspaces are kept in
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/pathwatch.h>
#include <base/timer.h>
#include <base/worker.h>
#include <functional>
#include <memory>
#include <optional>
#include <settings/state.h>
#include <string>

namespace desktop::compositor {

// Keeps the workspaces in the compositor's state on the user volume: read once /User is there, and
// rewritten whole a second after the arrangement last changed. Nothing is written before the file
// has been read, so a compositor that starts before the user volume attaches cannot replace a saved
// arrangement with its empty one. The file is read and written on a worker, since a write ends by
// waiting for the disk. See services/windows.md, Keeping workspaces.
class WorkspaceFile {
public:
  // Where the file is.
  static std::string path() { return settings::state::file("Compositor", "Workspaces.json"); }

  using Save = std::function<settings::Value()>;
  using Restore = std::function<void(const settings::Value *)>;

  // `save` makes what is written; `restore` is given what was read, once, or null for no usable
  // file. `files` is the worker, which must outlive this.
  WorkspaceFile(base::Executor &executor, base::Worker &files, Save save, Restore restore);
  ~WorkspaceFile();

  WorkspaceFile(const WorkspaceFile &) = delete;
  WorkspaceFile &operator=(const WorkspaceFile &) = delete;

  // Something that is saved may have changed. Saves a second after the last call, if what would be
  // written differs from what was.
  void changed();

  // Saves what is arranged now, then nothing more until resume(), and gives true once that is
  // written. For a stop: what is on screen when every program is asked to close is what should come
  // back, not the empty screen their closing leaves.
  base::Async<bool> hold();
  void resume();
  bool held() const { return held_; }

private:
  static constexpr uint64_t kSaveDelay = 1'000'000;

  // Reads the file if /User is there and it has not been read.
  void load();
  base::Task read();

  base::Task saveLater();
  base::Task saveNow();

  // Gives what is arranged as this is called to the worker to write, if it differs from what it was
  // last given, and gives whether it could be written.
  base::Async<bool> save();

  base::Executor &executor_;
  base::Worker &files_;
  Save save_;
  Restore restore_;
  base::Timer timer_;
  bool waiting_ = false;
  bool loading_ = false;
  bool loaded_ = false;
  bool held_ = false;

  // What was last read, or last given to the worker to write, so a change that comes back to it
  // writes nothing. None once a write has failed.
  std::optional<settings::Value> written_;

  // Follows /User until it appears. Declared last so it is destroyed first, while the rest is
  // still there for a callback in progress.
  std::unique_ptr<vfs::PathWatch> user_;
};
} // namespace desktop::compositor

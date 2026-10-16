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
#include <functional>
#include <memory>
#include <optional>
#include <settings/state.h>
#include <string>

namespace desktop::compositor {

// Keeps the workspaces in the compositor's state on the user volume: read once /User is there, and
// rewritten whole a second after the arrangement last changed. Nothing is written before the file
// has been read, so a compositor that starts before the user volume attaches cannot replace a saved
// arrangement with its empty one. See services/windows.md, Keeping workspaces.
class WorkspaceFile {
public:
  // Where the file is.
  static std::string path() { return settings::state::file("Compositor", "Workspaces.json"); }

  using Save = std::function<settings::Value()>;
  using Restore = std::function<void(const settings::Value &)>;

  // `save` makes what is written; `restore` is given what was read, once, if there was a file.
  WorkspaceFile(base::Executor &executor, Save save, Restore restore);
  ~WorkspaceFile();

  WorkspaceFile(const WorkspaceFile &) = delete;
  WorkspaceFile &operator=(const WorkspaceFile &) = delete;

  // Something that is saved may have changed. Saves a second after the last call, if what would be
  // written differs from what was.
  void changed();

  // Saves at once, then nothing more until resume(). For a stop: what is on screen when every
  // program is asked to close is what should come back, not the empty screen their closing leaves.
  void hold();
  void resume();

private:
  static constexpr uint64_t kSaveDelay = 1'000'000;

  // Reads the file if /User is there and it has not been read.
  void load();

  base::Task saveLater();
  void save();

  base::Executor &executor_;
  Save save_;
  Restore restore_;
  base::Timer timer_;
  bool waiting_ = false;
  bool loaded_ = false;
  bool held_ = false;

  // What was last read or written, so a change that comes back to it writes nothing.
  std::optional<settings::Value> written_;

  // Follows /User until it appears. Declared last so it is destroyed first, while the rest is
  // still there for a callback in progress.
  std::unique_ptr<vfs::PathWatch> user_;
};
} // namespace desktop::compositor

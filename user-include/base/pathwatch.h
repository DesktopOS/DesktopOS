/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Following a path
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <base/executor.h>
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <stdint.h>
#include <string>

namespace desktop::vfs {

// Follows a path and calls back when what it names may have changed. See "Following a path" in
// services/files.md.
//
// Built on Directory.watch, which reports changes to one directory's names. This watches the
// directory holding the path's last component, and when that directory, or any above it, does not
// exist yet, it watches the deepest one that does for the next component to appear. So a path whose
// directories are made later is followed from before they exist.
//
// Everything runs on the executor it is given, which belongs to one thread.
class Export PathWatch {
public:
  using Changed = std::function<void()>;

  // What a change has to concern to be reported: the name the path ends in, or any name in the
  // directory the path names, as a file browser showing that directory needs.
  enum class Scope : uint8_t { kName, kContents };

  // Follows `path`, which is absolute, from this process's root (see openRoot).
  //
  // `changed` runs on `executor`. It runs once at the start, whether or not the path is there, and
  // once whenever following the path's own directory begins later, so a caller that reads the path
  // there cannot miss a change made before following began. After that it runs once for each report
  // that the last component was added, removed, changed or replaced, and when its directory is
  // removed. It can run when nothing a caller can see changed, so a caller compares what it reads
  // with what it had.
  //
  // `settle` delays each call after a change by that many microseconds, so that a file changed in
  // several steps -- truncated, then written -- produces one call after the last step instead of
  // one that reads the file between them.
  //
  // With Scope::kContents the path names a directory, and following it watches that directory
  // itself: `changed` runs at the start, when following it begins, after any change to a name in
  // it, and when it is removed.
  PathWatch(base::Executor &executor, std::string path, Changed changed, uint64_t settle = 0,
            Scope scope = Scope::kName);

  // Stops following. `changed` is not called again, even from inside a call to it. A walk that is
  // in progress finishes on the executor before its resources are released.
  ~PathWatch();

  PathWatch(const PathWatch &) = delete;
  PathWatch &operator=(const PathWatch &) = delete;

  struct State;

private:
  std::shared_ptr<State> state_;
};

} // namespace desktop::vfs

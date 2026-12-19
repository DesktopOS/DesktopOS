/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pinned copies, kept on the user volume
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "clip.h"
#include "clipboard-index.h"
#include <base/async.h>
#include <base/executor.h>
#include <base/pathwatch.h>
#include <base/worker.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace desktop::compositor {

// The pinned entries of the clipboard's history, kept in the compositor's state on the user volume
// until they are unpinned: an index, Clipboard.json, rewritten whole as the workspaces file is, and
// each entry's bytes, its formats' end to end, in a file of its own under Clipboard/, written once
// as it is pinned and removed as it is unpinned. The index is read once /User is there, and nothing
// is written before, so a compositor that starts before the user volume attaches cannot replace
// what was kept. An entry's bytes are read only when it is used. The files are read and written on
// a worker, in the order asked. See services/windows.md, Clipboard history.
class ClipboardPins {
public:
  // `restore` is given what the index held, once, when /User is there; an index that does not
  // parse, or an entry in it that is malformed or past the bounds (parsePinned), is left out and
  // logged. `files` is the worker, which must outlive this.
  ClipboardPins(base::Executor &executor, base::Worker &files,
                std::function<void(std::vector<PinnedCopy>)> restore);
  ~ClipboardPins();

  ClipboardPins(const ClipboardPins &) = delete;
  ClipboardPins &operator=(const ClipboardPins &) = delete;

  // Where the index and the copies' files are.
  static std::string indexPath();
  static std::string directory();

  // Whether the index has been read, after which copies may be written.
  bool loaded() const { return loaded_; }

  // Writes `clip`'s bytes to a new file and gives its name, or empty when it cannot be written.
  base::Async<std::string> write(std::shared_ptr<const Clip> clip);

  // A saved copy's bytes, or null when its file is missing, of another size or unreadable.
  base::Async<std::shared_ptr<const Clip>> read(PinnedCopy copy) const;

  // Removes a copy's file, and rewrites the index to hold `copies`, in order. Both give whether
  // there was anything to do, once it is done.
  base::Async<bool> remove(std::string file);
  base::Async<bool> save(std::vector<PinnedCopy> copies);

private:
  // Reads the index if /User is there and it has not been read.
  void load();
  base::Task readIndex();

  base::Executor &executor_;
  base::Worker &files_;
  std::function<void(std::vector<PinnedCopy>)> restore_;
  bool loading_ = false;
  bool loaded_ = false;

  // Follows /User until it appears.
  std::unique_ptr<vfs::PathWatch> user_;
};
} // namespace desktop::compositor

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
#include <base/executor.h>
#include <base/pathwatch.h>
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
// what was kept. An entry's bytes are read only when it is used. Reading and writing take the
// compositor's thread for as long as they take. See services/windows.md, Clipboard history.
class ClipboardPins {
public:
  // `restore` is given what the index held, once, when /User is there; an index that does not
  // parse, or an entry in it that is malformed or past the bounds (parsePinned), is left out and
  // logged.
  ClipboardPins(base::Executor &executor, std::function<void(std::vector<PinnedCopy>)> restore);
  ~ClipboardPins();

  ClipboardPins(const ClipboardPins &) = delete;
  ClipboardPins &operator=(const ClipboardPins &) = delete;

  // Where the index and the copies' files are.
  static std::string indexPath();
  static std::string directory();

  // Whether the index has been read, after which copies may be written.
  bool loaded() const { return loaded_; }

  // Writes `clip`'s bytes to a new file and returns its name, or empty when it cannot be written.
  std::string write(const Clip &clip);

  // A saved copy's bytes, or null when its file is missing, of another size or unreadable.
  std::shared_ptr<const Clip> read(const PinnedCopy &copy) const;

  // Removes a copy's file.
  void remove(const std::string &file);

  // Rewrites the index to hold `copies`, in order.
  void save(const std::vector<PinnedCopy> &copies);

private:
  void load();

  base::Executor &executor_;
  std::function<void(std::vector<PinnedCopy>)> restore_;
  std::unique_ptr<vfs::PathWatch> user_;
  bool loaded_ = false;
};
} // namespace desktop::compositor

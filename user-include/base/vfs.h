/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Path walking
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/system/handle.h>
#include <desktop/export.h>
#include <filesystem.rpc.h>
#include <string>
#include <string_view>

// Client-side path walking.
//
// The namespace is deliberately not resolved by a service. Resolving paths where the tree lives
// would be simpler, but would make the namespace ambient authority: any program able to open it by
// name could reach everything. Instead a walk starts from a Directory handle the caller holds and
// only reaches what is below it, so the same path can name different files for processes with
// different roots. That is what makes containment free.
//
// In libbase-cpp because its descriptor table is built on it: opening by name is a walk from a
// Directory handle, and open() walks from the root. The Loader and test suite call it directly.
namespace desktop::vfs {

// The result of a walk. Exactly one member is valid; a path naming a directory returns `directory`,
// and the caller reads the one it asked for. Each closes with the result unless taken.
struct Opened {
  SystemCallError status = SystemCallError::kNotFound;
  base::Channel file;
  base::Channel directory;

  // A Stream, for a name of kind `stream` such as /dev/null, with `modified` and `inode` set below.
  // See services/files.md#devices.
  base::Channel stream;

  // Set, with `modified` and `inode`, for a name of kind `socket`, which has nothing to open. See
  // services/local-sockets.md#names.
  bool socket = false;

  // The device the opened object belongs to. Directory operations return zero while a walk stays on
  // its mount and a nonzero replacement when it crosses into another.
  uint64_t device = 0;

  // Set when the walk was told not to follow its last component and that component was a symbolic
  // link; the text and attributes are then the link's own. A stream's and a socket's attributes are
  // also set.
  bool symbolic = false;
  std::string target;
  uint64_t modified = 0;
  uint64_t inode = 0;
  bool readOnly = false;
  uint16_t mode = 0;

  // When the path's own last component was a symbolic link the walk followed, the link's text, as
  // `target` would hold it unfollowed; a link it leads to in turn is not recorded. Empty otherwise.
  // The Loader decides a linked program's declaration by it (library/loader.md#declared-use).
  std::string followed;

  // For a directory: where it is from the root, with every link on the way replaced by its target,
  // which is what a walk resuming from it needs. See Resume.
  std::string path;

  bool ok() const { return status == SystemCallError::kSuccess; }
};

// Part of a walk the caller has already made, so this one starts at `directory`, `depth` components
// along its path, rather than at `from`.
//
// The path is still the whole path from `from`, and none of its first `depth` components may be a
// link: a link met later whose target is absolute, or climbs out of `directory`, starts again from
// `from`. `directory` stays the caller's, and must leave at least one component to walk.
struct Resume {
  rpc::Directory::Client *directory = nullptr;
  size_t depth = 0;
  uint64_t device = 0;
};

// A channel to this process's root directory (the one open() walks from), and its device. Separate
// from the C library's, so it can be used with openPath on the caller's own executor.
Export SystemCallError openRoot(base::Channel &root, uint64_t &device);

// Walks path from the supplied Directory, ignoring leading/repeated slashes. Dot and dot-dot
// components are rejected; callers must normalize them before this capability-relative walk.
// Intermediate channels are closed; from is retained. followLast=false returns a final
// symlink's text and attributes, while earlier symlinks are still followed.
//
// A link's target may hold dot and dot-dot, which are resolved against the directories the walk
// opened to reach the link, never above `from`. An absolute target is walked from `from`. A path
// that a link leads back to `from` itself is kInvalid, as an empty path is, and more than 16 links
// in one walk kTooManyLinks.
Export base::Async<Opened> openPath(base::Executor &executor, rpc::Directory::Client &from,
                                    std::string_view path, uint64_t device = 0,
                                    bool followLast = true);

// openPath on this thread, for a blocking `from` (see base::rpc::Client). The directories opened on
// the way get blocking clients too.
Export Opened openPath(rpc::Directory::Client &from, std::string_view path, uint64_t device = 0,
                       bool followLast = true, const Resume *resume = nullptr);

// The directory containing a path's last component, and the component, as creating and removing
// need.
//
// Names are created in a directory rather than at a path, for the same reason paths are walked: the
// directory is the capability, and the name is what it is asked to act on.
struct Parent {
  SystemCallError status = SystemCallError::kNotFound;

  // The directory containing the name. Invalid when the path has one component, meaning the
  // directory the walk started from, which the caller already has.
  base::Channel directory;

  // The last component: what to create, remove or rename within `directory`.
  std::string name;

  uint64_t device = 0;

  bool ok() const { return status == SystemCallError::kSuccess; }
};

// Walks all but the last component of `path` and returns that directory and the name, with the same
// restrictions as openPath.
//
// With `followLast`, a final symbolic link is resolved and the result is its target's parent and
// name. Metadata operations use that; creation, removal and rename do not, since they act on the
// link itself.
Export base::Async<Parent> openParent(base::Executor &executor, rpc::Directory::Client &from,
                                      std::string_view path, uint64_t device = 0,
                                      bool followLast = false);

// openParent on this thread, for a blocking `from`, as openPath has.
Export Parent openParent(rpc::Directory::Client &from, std::string_view path, uint64_t device = 0,
                         bool followLast = false);
} // namespace desktop::vfs

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Path walking
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/system/handle.h>
#include <desktop/export.h>
#include <filesystem.rpc.h>
#include <string>
#include <string_view>

// Walking a path, on the caller's side.
//
// This is the half of the namespace that is deliberately not a service. Paths are convenient and
// resolving them where the tree lives would be simpler -- and would make the namespace ambient
// authority: every program able to open it by name would reach everything in it. Here instead, a
// walk starts from a Directory handle the caller already holds and can reach only what is under it,
// so the same string names different files to two processes holding different roots. That is the
// whole of what containment costs, and it is why it is free.
//
// In libbase-cpp, because the descriptor table there is built on it: reaching a file by name is a
// walk from a Directory handle, and open() is the caller with no choice about it. The Loader and
// the test suite walk paths directly and reach the same code.
namespace desktop::vfs {

// What a walk ended at. Exactly one of the two is valid, and `directory` is what a path naming a
// directory answers with -- the caller says which it wanted by which one it reads.
struct Opened {
  SystemCallError status = SystemCallError::kNotFound;
  ChannelHandle file;
  ChannelHandle directory;

  // The device the opened object belongs to. Directory operations return zero while a walk stays
  // on its current mount and a nonzero replacement when it crosses one.
  uint64_t device = 0;

  // Set when a walk was asked not to follow its last component and that component was a symbolic
  // link. Its text and attributes are the link's, rather than those of what it names.
  bool symbolic = false;
  std::string target;
  uint64_t modified = 0;
  uint64_t inode = 0;
  bool readOnly = false;

  bool ok() const { return status == SystemCallError::kSuccess; }
};

// A channel to this process's root directory, the one open() walks paths from, and its device.
// The caller owns the channel. It is separate from the C library's own, so a caller can use it with
// openPath on an executor of its own.
Export SystemCallError openRoot(ChannelHandle &root, uint64_t &device);

// Walks path from the supplied Directory, ignoring leading/repeated slashes. Dot and dot-dot
// components are rejected; callers must normalize them before this capability-relative walk.
// Intermediate channels are closed; from is retained. followLast=false returns a final
// symlink's text and attributes, while earlier symlinks are still followed.
Export base::Async<Opened> openPath(base::Executor &executor, rpc::Directory::Client &from,
                                    std::string_view path, uint64_t device = 0,
                                    bool followLast = true);

// Where a path's last component would go, which is what making one and taking one out need.
//
// A name is created in a directory rather than at a path, for the reason a path is walked rather
// than resolved: the directory is the capability and the name is what it is being asked to do
// something with.
struct Parent {
  SystemCallError status = SystemCallError::kNotFound;

  // The directory holding the name. **Invalid when the path had one component**, which means the
  // directory the walk started from -- there is nothing above it to hand back, and the caller
  // already has it.
  ChannelHandle directory;

  // The last component, which is what to create, remove or rename within `directory`.
  std::string name;

  uint64_t device = 0;

  bool ok() const { return status == SystemCallError::kSuccess; }
};

// Walks everything but the last component of `path`, and hands back that directory and the name.
// The same refusals openPath makes, for the same reasons.
// With `followLast`, a final symbolic link is resolved too and the answer is the effective target's
// parent and name. Metadata operations use that form; creation, removal and rename leave it false
// because those operate on the link's name itself.
Export base::Async<Parent> openParent(base::Executor &executor, rpc::Directory::Client &from,
                                      std::string_view path, uint64_t device = 0,
                                      bool followLast = false);
} // namespace desktop::vfs

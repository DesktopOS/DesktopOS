/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   posix_spawn
 *   Desktop Base Library
 **********************************************************/
#include <base/spawn.h>
#include <errno.h>
#include <frg/string.hpp>
#include <mlibc/allocator.hpp>
#include <mlibc/spawn-types.hpp>
#include <spawn.h>

// posix_spawn() and posix_spawnp(), in place of the body of mlibc's, which forks
// (tools/mlibc-overlay.py routes both here). A child is started by the Loader with three streams,
// as desktop::base::spawn describes, so the file actions are translated into those three:
//
// - adddup2 onto descriptor 0, 1 or 2 chooses that stream. Onto any other descriptor it is
//   ENOTSUP, since a child has no others.
// - addclose is accepted and does nothing, for the same reason: no descriptor but the three
//   streams reaches a child.
// - addchdir names the child's working directory, each relative one taken from the one before, as
//   chdir() calls in a forked child would be. desktop::base::spawn resolves the result against this
//   process's working directory and checks it once, after the actions are applied. Without one the
//   child starts in this process's working directory.
// - addopen and addfchdir are ENOTSUP.
//
// Of the attributes, the signal mask and defaults are accepted and ignored, since signals are never
// delivered asynchronously. Process groups, scheduling and POSIX_SPAWN_RESETIDS are ENOTSUP.
//
// Both functions resolve the name as the Loader does: a bare name within /Desktop/Apps (or a user
// bundle), or an absolute path; a relative path with a slash is taken from the child's working
// directory. posix_spawnp() does not search PATH.
namespace mlibc {
namespace {
constexpr int kDuplicate = 2;       // FDOP_DUP2 in mlibc's spawn.cpp
constexpr int kClose = 1;           // FDOP_CLOSE
constexpr int kChangeDirectory = 4; // FDOP_CHDIR
constexpr short kIgnoredFlags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;

size_t count(char *const list[]) {
  size_t found = 0;
  while (list && list[found]) {
    ++found;
  }
  return found;
}
} // namespace

int desktop_spawn(pid_t *result, const char *path, const posix_spawn_file_actions_t *actions,
                  const posix_spawnattr_t *attributes, char *const arguments[],
                  char *const environment[]) {
  const auto *operations = desktop::base::spawnOperations();
  if (!operations || !operations->start) {
    return ENOSYS;
  }

  if (const auto *attribute = __mlibc_spawnattr::from(attributes);
      attribute && (attribute->__flags & ~kIgnoredFlags)) {
    return ENOTSUP;
  }

  // -1 passes on this process's own stream; anything else is a descriptor served to the child.
  int streams[3] = {-1, -1, -1};
  frg::string<MemoryAllocator> directory{getAllocator()};
  bool changed = false;
  if (const auto *list = __mlibc_spawn_file_actions::from(actions)) {
    for (const auto &action : list->ops) {
      if (action.cmd == kClose) {
        continue;
      }

      if (action.cmd == kChangeDirectory) {
        if (!changed || (action.path.size() && (action.path[0] == '/'))) {
          directory = action.path;
        } else {
          directory += '/';
          directory += frg::string_view{action.path.data(), action.path.size()};
        }
        changed = true;
        continue;
      }

      if ((action.cmd != kDuplicate) || (action.fd < 0) || (action.fd > 2)) {
        return ENOTSUP;
      }

      // A source that is itself one of the three takes what that stream has become, as the
      // actions applied in order would. Its own stream, unchanged, is passed as a descriptor
      // unless it lands where it already is.
      int source = action.srcfd;
      if ((source >= 0) && (source <= 2)) {
        if (streams[source] >= 0) {
          source = streams[source];
        } else if (source == action.fd) {
          source = -1;
        }
      }
      streams[action.fd] = source;
    }
  }

  desktop::base::SpawnRequest request;
  request.name = path;
  request.arguments = arguments;
  request.argumentCount = count(arguments);
  request.environment = environment;
  request.environmentCount = count(environment);
  request.input = streams[0];
  request.output = streams[1];
  request.error = streams[2];
  request.directory = changed ? directory.data() : nullptr;

  uint64_t id = 0;
  if (int error = operations->start(request, &id)) {
    return error;
  }

  if (result) {
    *result = static_cast<pid_t>(id);
  }
  return 0;
}
} // namespace mlibc

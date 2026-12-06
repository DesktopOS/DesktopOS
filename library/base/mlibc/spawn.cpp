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
#include <frg/vector.hpp>
#include <mlibc/allocator.hpp>
#include <mlibc/spawn-types.hpp>
#include <spawn.h>

// posix_spawn() and posix_spawnp(), in place of the body of mlibc's, which forks
// (tools/mlibc-overlay.py routes both here). A child is started by the Loader with three streams
// and whatever else desktop::base::spawn gives it, so the file actions are translated into those:
//
// - adddup2 onto descriptor 0, 1 or 2 chooses that stream. Onto any other descriptor it gives the
//   child that descriptor, which must be one that passes over a local socket
//   (services/local-sockets.md#what-can-be-passed). Anything else fails the spawn with EOPNOTSUPP.
//   A source that an earlier action placed is what that action placed there.
// - addclose of a descriptor above 2 that an earlier adddup2 placed takes it back. Otherwise it is
//   accepted and does nothing: no descriptor reaches a child unless an action places it.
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

  // -1 passes on this process's own stream; anything else is a descriptor given to the child, as
  // itself where it can be and served to it otherwise.
  int streams[3] = {-1, -1, -1};

  // Descriptors placed above the streams, each where the child gets it and the descriptor here.
  frg::vector<desktop::base::SpawnDescriptor, MemoryAllocator> above{getAllocator()};
  auto placedAbove = [&](int target) -> desktop::base::SpawnDescriptor * {
    for (auto &placed : above) {
      if (placed.to == target) {
        return &placed;
      }
    }
    return nullptr;
  };
  frg::string<MemoryAllocator> directory{getAllocator()};
  bool changed = false;
  if (const auto *list = __mlibc_spawn_file_actions::from(actions)) {
    for (const auto &action : list->ops) {
      if (action.cmd == kClose) {
        if (auto *placed = (action.fd > 2) ? placedAbove(action.fd) : nullptr) {
          *placed = above.back();
          above.pop();
        }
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

      if ((action.cmd != kDuplicate) || (action.fd < 0)) {
        return ENOTSUP;
      }

      // A source that is itself one of the three takes what that stream has become, as the
      // actions applied in order would. Its own stream, unchanged, is passed as a descriptor
      // unless it lands where it already is. A source placed above them takes what was placed.
      int source = action.srcfd;
      if ((source >= 0) && (source <= 2)) {
        if (streams[source] >= 0) {
          source = streams[source];
        } else if (source == action.fd) {
          source = -1;
        }
      } else if (const auto *placed = placedAbove(source)) {
        source = placed->from;
      }

      if (action.fd <= 2) {
        streams[action.fd] = source;
      } else if (auto *placed = placedAbove(action.fd)) {
        placed->from = source;
      } else {
        above.push_back({source, action.fd});
      }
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
  request.descriptors = above.data();
  request.descriptorCount = above.size();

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

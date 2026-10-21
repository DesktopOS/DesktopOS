/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Waiting for files to change
 *   toybox port
 **********************************************************/
#include "watch.h"

#include <base/executor.h>
#include <base/pathwatch.h>
#include <cerrno>
#include <deque>
#include <memory>
#include <vector>

// The watches' walks and calls run on an executor of their own, which runs only inside
// file_watch_wait. A change reported meanwhile waits in the port until the next call.
struct file_watch {
  desktop::base::Executor executor;
  std::vector<std::unique_ptr<desktop::vfs::PathWatch>> watches;

  // Indices reported and not yet returned, each at most once, oldest first.
  std::deque<int> changed;
  std::vector<bool> pending;
};

extern "C" {

struct file_watch *file_watch_create(void) {
  auto *watch = new (std::nothrow) file_watch;
  if (!watch) {
    errno = ENOMEM;
    return nullptr;
  }
  if (!watch->executor.valid()) {
    delete watch;
    errno = ENOMEM;
    return nullptr;
  }
  return watch;
}

int file_watch_add(struct file_watch *watch, const char *path) {
  if (!path || (*path != '/')) {
    errno = EINVAL;
    return -1;
  }

  auto index = static_cast<int>(watch->watches.size());
  watch->pending.push_back(false);
  watch->watches.push_back(
      std::make_unique<desktop::vfs::PathWatch>(watch->executor, path, [watch, index] {
        if (!watch->pending[index]) {
          watch->pending[index] = true;
          watch->changed.push_back(index);
        }
        watch->executor.stop();
      }));
  return index;
}

int file_watch_wait(struct file_watch *watch) {
  while (watch->changed.empty()) {
    watch->executor.run();
  }

  auto index = watch->changed.front();
  watch->changed.pop_front();
  watch->pending[index] = false;
  return index;
}
}

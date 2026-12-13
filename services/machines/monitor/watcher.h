/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Watching the directories Linux holds
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace desktop::machines::monitor::virtio {

// What the watcher reports of one directory.
struct DirectoryEvent {
  enum class Kind {
    // Watching began: any change from here on is reported.
    kWatching,

    // Names changed. Without `complete`, more changed than are listed, and every name is to be
    // looked at again.
    kChanged,

    // The directory is no longer watched: it was removed, or its volume went away.
    kEnded,
  };

  // One name a change was reported for, and whether the change was to what it holds rather than
  // its being added or removed.
  struct Name {
    std::string name;
    bool changed = false;
  };

  uint64_t id = 0;
  Kind kind = Kind::kChanged;
  std::vector<Name> names;
  bool complete = true;
};

// Watches directories with Directory.watch, on a thread of its own, and tells `report` what changes
// in each, on that thread. A watch that fails for a reason that may pass is made again, and reports
// that everything is to be looked at again. See services/machines.md#changes-on-the-host.
class Watcher {
public:
  explicit Watcher(std::function<void(DirectoryEvent)> report);
  ~Watcher();

  Watcher(const Watcher &) = delete;
  Watcher &operator=(const Watcher &) = delete;

  // Watches the directory at `path` as `id`, in place of any watch `id` had.
  void watch(uint64_t id, std::string path);

  // Stops watching `id`, which reports nothing more.
  void unwatch(uint64_t id);

  // Stops every watch.
  void unwatchAll();

  struct State;

private:
  std::shared_ptr<State> state_;
};
} // namespace desktop::machines::monitor::virtio

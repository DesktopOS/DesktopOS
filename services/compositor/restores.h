/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Keeping what brings programs back to their windows
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/timer.h>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <window/restore.h>

namespace desktop::compositor {

// Has the Policy service keep what windows' programs say brings them back (Window.setRestore), and
// forget it with the window, half a second after the last change, one call at a time and the latest
// for each window. See services/restore.md.
class RestoreRecords {
public:
  // An application, as the Loader names it, and the id its record gives a window.
  using Name = std::pair<std::string, std::string>;

  explicit RestoreRecords(base::Executor &executor) : executor_(executor) {}

  RestoreRecords(const RestoreRecords &) = delete;
  RestoreRecords &operator=(const RestoreRecords &) = delete;

  void keep(const std::string &application, window::Restore restore);
  void forget(const std::string &application, const std::string &id);

  // Forgets all but those of these windows, before anything kept or forgotten meanwhile.
  void retain(std::vector<Name> windows);

  // Sends what is waiting now, and gives true once it is kept, or false when some could not be.
  base::Async<bool> flush();

private:
  static constexpr auto kDelay = std::chrono::milliseconds(500);

  void changed();
  base::Task sendLater();

  // Sends until nothing waits. One at a time.
  base::Async<bool> send();

  base::Executor &executor_;
  base::AsyncMutex sending_{executor_};
  base::Timer timer_;
  bool waiting_ = false;

  // What to keep for each window, or nothing for one to forget, and the windows to retain first.
  std::map<Name, std::optional<window::Restore>> pending_;
  std::optional<std::vector<Name>> retained_;
};
} // namespace desktop::compositor

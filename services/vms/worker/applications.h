/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Linux's applications in the launcher
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <base/waiters.h>
#include <memory>
#include <stdint.h>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::vms::worker {

// Keeps a launch entry with the Open service for each application of Linux's, as the agent tells of
// them, so that the launcher lists them, and knows which of them a window is of. The Open service
// opens one through VmManager. See services/vms/bridge.md#applications.
//
// Everything runs on the executor it is given, and is called from its thread.
class Applications {
public:
  explicit Applications(base::Executor &executor)
      : executor_(executor), told_(executor), changed_(executor) {}

  // The agent has connected, and tells of them all from the start.
  void start() { arriving_.clear(); }

  // Keeps no entries, as for an isolated guest, so that no window is for one. Called before
  // start().
  void keepNone() { keepsNone_ = true; }

  // An application, as the agent's Application message describes it, and that those since start()
  // or the last time are all there are.
  void add(std::string_view payload);
  void all();

  // The id of the entry a window is for, by the name Linux gives its application, or that name
  // where there is none, which its places are remembered by (window::Window::open). Waits a moment
  // for the agent to tell of them, as it does when Linux starts or resumes.
  base::Async<std::string> entryFor(std::string name);

  // The id of the entry of the first of `names` that has one, or nothing. Waits as entryFor does.
  base::Async<std::string> entryAmong(std::vector<std::string> names);

private:
  struct Picture {
    uint32_t side;
    std::string pixels;
    bool operator==(const Picture &) const = default;
  };

  struct Application {
    std::string id;
    std::string name;
    std::vector<std::string> keywords;
    // What its windows may be named, the likeliest first.
    std::vector<std::string> windows;
    std::vector<std::string> types;
    std::vector<std::string> schemes;
    std::vector<Picture> icon;
    bool operator==(const Application &) const = default;
  };

  // Waits, once, for the agent to tell of them.
  base::Async<bool> beTold();
  const Application *find(std::string_view name) const;

  base::Task keep();
  base::Async<bool> keepAll(std::vector<Application> applications);
  base::Async<SystemCallError> keepOne(const Application &application, const std::string &name);
  base::Task endWait();

  base::Executor &executor_;
  bool keepsNone_ = false;
  std::vector<Application> arriving_;
  std::vector<Application> known_;
  // Whether the agent has told of them all, or has been given long enough to; notified as it does.
  bool ready_ = false;
  bool waiting_ = false;
  base::Waiters told_;

  // The entries kept, as they were last told of, and whether keeping them is under way and whether
  // there is something newer to keep.
  std::vector<Application> kept_;
  bool asked_ = false;
  bool keeping_ = false;
  bool stale_ = false;
  base::Waiters changed_;
  std::unique_ptr<base::rpc::Client> transport_;
};
} // namespace desktop::vms::worker

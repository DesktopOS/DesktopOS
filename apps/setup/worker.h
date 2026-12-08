/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Setup's work on disks
 *   Desktop Applications
 **********************************************************/
#pragma once
#include "../../library/setup/disks.h"
#include "../../library/setup/install.h"

#include <base/async.h>
#include <base/delivery.h>
#include <base/executor.h>
#include <base/timer.h>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace desktop::setup::app {

// Whether the running build can be installed on a disk: everything in the way, or where it would
// go. The pointers are into the survey beside it.
struct Prospect {
  std::vector<Obstacle> obstacles;
  Target target;
};

// The running build, and whether it can be installed anywhere, or why not.
struct Running {
  std::string version;
  bool installable = false;
  Obstacle problem;
};

// What the machine's disks hold, as one survey found them. The worker hands it to the window whole,
// and neither changes it afterward.
struct Disks {
  Survey survey;

  // What an unmounted partition holds, by its name, and what a disk without partitions does, by the
  // disk's, as recognize() and holding() say it. Nothing for one that holds nothing recognized.
  std::map<std::string, std::string, std::less<>> held;

  Running running;

  // By the disk's name.
  std::map<std::string, Prospect, std::less<>> prospects;
};
using Found = std::shared_ptr<const Disks>;

// What an operation has to tell the person besides whether it failed: the recovery key of a volume
// it made, the build it installed, or why there was nothing to do.
struct Told {
  std::string recovery;
  std::string installed;
  std::string note;
};

// How an operation ended, and why it failed, the cause first.
struct Outcome {
  bool okay = false;
  std::vector<std::string> problems;
  Told told;
};

// How far an operation has got: what it last finished, or the stage it is in.
struct Progress {
  std::string step;
  Stage stage = Stage::kWriting;
  std::string name;
  uint64_t done = 0;
  uint64_t total = 0;
};

// Does the setup library's work on a thread of its own, since fetching and writing files block it,
// and tells the window's executor what it found and how it is getting on. One operation runs at a
// time. The disks are surveyed when it starts, after each operation, and when a disk or a partition
// comes or goes.
class Worker {
public:
  // Called on the window's thread.
  struct Events {
    std::function<void(Found)> surveyed;
    std::function<void(Progress)> progress;

    // The services could not be reached, so there is nothing to show.
    std::function<void(std::string)> failed;
  };

  // What an operation does, on the worker's thread. `told` is the outcome's.
  using Operation = std::function<base::Async<bool>(Services &services, Told &told)>;

  Worker(base::Executor &window, Events events);
  ~Worker() { stop(); }
  Worker(const Worker &) = delete;
  Worker &operator=(const Worker &) = delete;

  bool start();

  // Runs an operation, and surveys the disks before answering on the window's thread. Nothing once
  // stopped.
  base::Async<std::optional<Outcome>> perform(Operation operation);

  // Surveys the disks again.
  void refresh();

  // Ends the thread, once what blocks it is done. An operation that has not finished is abandoned
  // where it was, so the window is not closed during one. Idempotent.
  void stop();

private:
  // What an operation says, kept for its outcome and passed on to the window.
  class Relay : public Report {
  public:
    explicit Relay(Worker &worker) : worker_(worker) {}
    void problem(Problem kind, const std::string &text) override;
    void step(const std::string &text) override;
    void progress(Stage stage, const std::string &name, uint64_t done, uint64_t total) override;

    std::vector<std::string> problems;

  private:
    Worker &worker_;
    Stage stage_ = Stage::kWriting;
    std::string name_;
    uint64_t shown_ = 0;
  };

  base::Task connecting();
  base::Task following();
  base::Task performing(Operation operation);
  base::Task surveying();
  base::Async<bool> look();

  base::Executor &window_;
  Events events_;

  // The rest belongs to the worker's thread once it has started.
  base::Executor executor_;
  Relay relay_;
  Services services_;
  base::AsyncMutex working_;
  base::Timer settling_;

  // Answers the operation running. The window's thread sets it before the worker is given the
  // operation, and drops it once the thread has ended, so an abandoned one is answered with
  // nothing.
  std::optional<base::Delivery<Outcome>::Sender> answer_;

  std::thread thread_;
  bool stopped_ = false;
};
} // namespace desktop::setup::app

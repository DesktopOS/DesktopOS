/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Setup's work on disks
 *   Desktop Applications
 **********************************************************/
#include "worker.h"
#include "../../library/setup/build.h"
#include "../../library/setup/format.h"

#include <chrono>
#include <utility>

namespace desktop::setup::app {
namespace {

// How long after a partition comes or goes the disks are surveyed, since the VFS mounts what came a
// moment after the partition layer says so.
constexpr auto kSettling = std::chrono::milliseconds(700);

// A stage is shown again each time it gets this much further, in its hundredths.
constexpr uint64_t kParts = 100;
} // namespace

void Worker::Relay::problem(Problem, const std::string &text) { problems.push_back(text); }

void Worker::Relay::step(const std::string &text) {
  worker_.window_.post(
      [this, progress = Progress{.step = text}] { worker_.events_.progress(progress); });
}

void Worker::Relay::progress(Stage stage, const std::string &name, uint64_t done, uint64_t total) {
  auto part = total ? done * kParts / total : 0;
  if ((stage == stage_) && (name == name_) && (part == shown_)) {
    return;
  }
  stage_ = stage;
  name_ = name;
  shown_ = part;
  worker_.window_.post([this, progress = Progress{"", stage, name, done, total}] {
    worker_.events_.progress(progress);
  });
}

Worker::Worker(base::Executor &window, Events events)
    : window_(window), events_(std::move(events)), relay_(*this), services_(executor_, relay_),
      working_(executor_) {}

bool Worker::start() {
  if (!executor_.valid()) {
    return false;
  }
  settling_ = base::Timer::create();
  executor_.spawn(connecting());
  thread_ = std::thread([this] { executor_.run(); });
  return true;
}

void Worker::stop() {
  if (std::exchange(stopped_, true)) {
    return;
  }
  if (thread_.joinable()) {
    // Posted, since a stop before the thread's run has started would be forgotten.
    executor_.post([this] { executor_.stop(); });
    thread_.join();
  }
  answer_.reset();
}

base::Async<std::optional<Outcome>> Worker::perform(Operation operation) {
  if (stopped_ || answer_) {
    co_return std::nullopt;
  }
  base::Delivery<Outcome> delivery(window_);
  answer_ = delivery.sender();
  executor_.post([this, operation = std::move(operation)]() mutable {
    executor_.spawn(performing(std::move(operation)));
  });
  auto outcome = co_await delivery;
  answer_.reset();
  co_return outcome;
}

void Worker::refresh() {
  if (!stopped_) {
    executor_.post([this] { executor_.spawn(surveying()); });
  }
}

base::Task Worker::connecting() {
  auto connected = co_await services_.connect();
  if (!connected) {
    auto why = relay_.problems.empty() ? std::string("the disks cannot be reached")
                                       : relay_.problems.front();
    window_.post([this, why = std::move(why)] { events_.failed(why); });
    co_return;
  }
  executor_.spawn(following());
}

base::Task Worker::following() {
  uint64_t generation = 0;
  for (;;) {
    auto request = services_.volumes().watchRequest();
    request.setGeneration(generation);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return;
    }

    // The first answer is what there is already, which is mounted.
    if (generation) {
      settling_.setAfter(kSettling);
      (void)co_await base::Awaitable(executor_, settling_.handle());
    }
    generation = answer.results().getGeneration();
    auto held = co_await working_.lock();
    (void)co_await look();
  }
}

base::Task Worker::surveying() {
  auto held = co_await working_.lock();
  (void)co_await look();
}

base::Task Worker::performing(Operation operation) {
  auto held = co_await working_.lock();
  relay_.problems.clear();
  Outcome outcome;
  outcome.okay = co_await operation(services_, outcome.told);
  outcome.problems = std::exchange(relay_.problems, {});
  (void)co_await look();
  relay_.problems.clear();

  // A copy, since the window drops its own as soon as it has been answered.
  auto answer = *answer_;
  answer(std::move(outcome));
}

// Surveys the disks for the window.
base::Async<bool> Worker::look() {
  auto disks = std::make_shared<Disks>();
  if (!co_await survey(services_, disks->survey)) {
    co_return false;
  }
  for (const auto &partition : disks->survey.partitions) {
    if (!partition.mount) {
      if (auto what = co_await recognize(services_, partition); !what.empty()) {
        disks->held[partition.name] = std::move(what);
      }
    }
  }
  for (const auto &disk : disks->survey.disks) {
    if (auto what = co_await holding(services_, disks->survey, disk); !what.empty()) {
      disks->held[disk.name] = std::move(what);
    }
  }

  // Which build is running, whether it can be installed, and what is in the way on each disk.
  RunningBuild running(services_, disks->survey);
  relay_.problems.clear();
  auto identified = co_await running.identify();
  disks->running.version = running.version();
  disks->running.installable = identified && !running.directory().empty();
  if (!identified) {
    disks->running.problem = {Problem::kFailed, relay_.problems.empty()
                                                    ? std::string("the running build is not known")
                                                    : relay_.problems.front()};
  } else if (running.directory().empty()) {
    disks->running.problem = {Problem::kNoBootFiles, RunningBuild::missing()};
  }
  relay_.problems.clear();
  for (const auto &disk : disks->survey.disks) {
    auto &prospect = disks->prospects[disk.name];
    prospect.obstacles = obstacles(disks->survey, disk, running, prospect.target);
  }
  window_.post([this, found = Found(std::move(disks))] { events_.surveyed(found); });
  co_return true;
}
} // namespace desktop::setup::app

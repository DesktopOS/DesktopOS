/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Work on another thread
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/log.h>
#include <base/system/thread.h>
#include <base/trace.h>
#include <base/worker.h>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string_view>
#include <thread>

namespace desktop::base {

struct Worker::State {
  explicit State(const char *name) : name(name) {}

  // A function given, and the flow it was given under, which is the thread's while it runs. See
  // library/trace.md#flows.
  struct Given {
    std::function<void()> work;
    uint64_t flow;
  };

  const char *name;
  std::thread thread;

  // Whether starting the thread has failed, after which functions run where they are given.
  bool threadless = false;

  // Guards what follows.
  std::mutex lock;
  std::condition_variable wake;
  std::deque<Given> waiting;
  bool stopping = false;

  void loop() {
    std::string_view called(name);
    (void)threadSetName(kCurrentThread, called.data(), called.size());
    std::unique_lock held(lock);
    for (;;) {
      if (waiting.empty()) {
        if (stopping) {
          return;
        }
        // Nothing else writes this thread's records out while it waits.
        held.unlock();
        traceFlush();
        held.lock();
        wake.wait(held, [this] { return stopping || !waiting.empty(); });
        continue;
      }
      auto given = std::move(waiting.front());
      waiting.pop_front();
      held.unlock();
      {
        TraceFlowScope flow(given.flow);
        given.work();
        given.work = nullptr;
      }
      held.lock();
    }
  }
};

Worker::Worker(Executor &executor, const char *name)
    : executor_(executor), state_(std::make_unique<State>(name)) {}

Worker::~Worker() {
  if (!state_->thread.joinable()) {
    return;
  }
  {
    std::lock_guard held(state_->lock);
    state_->stopping = true;
  }
  state_->wake.notify_one();
  state_->thread.join();
}

void Worker::give(std::function<void()> work) {
  auto &state = *state_;
  if (!state.thread.joinable() && !state.threadless) {
    try {
      state.thread = std::thread([&state] { state.loop(); });
    } catch (const std::exception &thrown) {
      state.threadless = true;
      logWarning("The thread %s could not be started (%s); its work holds up the thread that asks "
                 "for it.",
                 state.name, thrown.what());
    }
  }
  if (state.threadless) {
    work();
    return;
  }
  {
    std::lock_guard held(state.lock);
    state.waiting.push_back({std::move(work), traceFlow()});
  }
  state.wake.notify_one();
}
} // namespace desktop::base

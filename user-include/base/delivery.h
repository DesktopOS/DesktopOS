/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Cross-thread delivery
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/executor.h>
#include <coroutine>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace desktop::base {

// A value another thread hands to a coroutine on an executor's thread, as a worker thread hands
// back what it computed. The coroutine awaits the Delivery; the other thread calls a Sender with
// the value, once, which resumes the coroutine on the executor's thread through Executor::post. The
// await gives the value, or nothing once every Sender is gone without delivering one. Awaited by
// one coroutine, once. See library/executor.md, Other threads.
//
// A Sender reaches the executor itself, not only its port: delivering posts to it, and so does
// dropping the last copy without delivering. Every copy must be gone before the executor is.
template <typename T> class Delivery {
  struct State {
    Executor &executor;
    std::mutex lock;
    std::optional<T> value;
    bool done = false;
    std::coroutine_handle<> waiter;
    explicit State(Executor &executor) : executor(executor) {}

    // Keeps the first delivery, and resumes the waiter on the executor's thread, where it is read
    // again under the lock in case its coroutine went away first.
    static void finish(const std::shared_ptr<State> &state, std::optional<T> value) {
      {
        std::lock_guard held(state->lock);
        if (state->done) {
          return;
        }
        state->done = true;
        state->value = std::move(value);
      }
      state->executor.post([state] {
        std::coroutine_handle<> waiter;
        {
          std::lock_guard held(state->lock);
          waiter = std::exchange(state->waiter, {});
        }
        if (waiter) {
          state->executor.ready(waiter);
        }
      });
    }
  };

  // What every Sender shares: the last one going delivers nothing, if nothing was delivered.
  struct Link {
    std::shared_ptr<State> state;
    ~Link() { State::finish(state, std::nullopt); }
  };

public:
  // Delivers from any thread. Copies share one delivery.
  class Sender {
  public:
    void operator()(T value) const { State::finish(link_->state, std::move(value)); }

  private:
    friend class Delivery;
    explicit Sender(std::shared_ptr<Link> link) : link_(std::move(link)) {}
    std::shared_ptr<Link> link_;
  };

  explicit Delivery(Executor &executor) : state_(std::make_shared<State>(executor)) {}
  Delivery(const Delivery &) = delete;
  Delivery &operator=(const Delivery &) = delete;

  // A coroutine destroyed while it waits is not resumed.
  ~Delivery() {
    std::lock_guard held(state_->lock);
    state_->waiter = {};
  }

  // The sender for this delivery. Call it on the executor's thread before handing it over.
  Sender sender() {
    auto link = link_.lock();
    if (!link) {
      link = std::make_shared<Link>();
      link->state = state_;
      link_ = link;
    }
    return Sender(std::move(link));
  }

  bool await_ready() {
    std::lock_guard held(state_->lock);
    return state_->done;
  }
  bool await_suspend(std::coroutine_handle<> waiter) {
    std::lock_guard held(state_->lock);
    if (state_->done) {
      return false;
    }
    state_->waiter = waiter;
    return true;
  }
  std::optional<T> await_resume() {
    std::lock_guard held(state_->lock);
    return std::move(state_->value);
  }

private:
  std::shared_ptr<State> state_;
  std::weak_ptr<Link> link_;
};
} // namespace desktop::base

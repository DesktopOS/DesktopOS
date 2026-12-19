/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Work on another thread
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/delivery.h>
#include <base/executor.h>
#include <desktop/export.h>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace desktop::base {

// A thread for work that would hold up an executor's: reading and writing files, decoding, copying
// much memory. run() gives it a function and awaits what the function returns, while the executor's
// thread goes on with everything else. See library/executor.md, Workers.
//
// Functions run one at a time in the order they were given, so writes to one file stay in order.
// Work that should not wait for other work has a worker of its own.
//
// The thread starts with the first function. Where it cannot be started, functions run on the
// executor's thread instead.
//
// Used from the executor's thread alone, and destroyed before the executor.
class Export Worker {
public:
  // `name` is the thread's, for whoever lists it. Not copied.
  explicit Worker(Executor &executor, const char *name = "worker");

  // Waits for every function it was given. A coroutine still awaiting one is resumed if the
  // executor runs again.
  ~Worker();

  Worker(const Worker &) = delete;
  Worker &operator=(const Worker &) = delete;

  // What awaiting a function gives: what it returns, or true for one that returns nothing.
  template <typename Work>
  using Answer = std::conditional_t<std::is_void_v<std::invoke_result_t<Work &>>, bool,
                                    std::invoke_result_t<Work &>>;

  // Runs `work` on the worker's thread and gives what it returns, or throws what it threw. Given to
  // the thread at once, awaited or not.
  //
  // `work` runs to its end even if the coroutine awaiting it is destroyed, so it owns all it uses:
  // it captures values and shared pointers rather than references. What it captured is destroyed
  // before the await ends, on the worker's thread.
  template <typename Work> Async<Answer<Work>> run(Work work) {
    struct Outcome {
      std::optional<Answer<Work>> answer;
      std::exception_ptr thrown;
    };
    Delivery<Outcome> delivery(executor_);
    give([held = std::make_shared<Work>(std::move(work)), sender = delivery.sender()]() mutable {
      Outcome outcome;
      try {
        if constexpr (std::is_void_v<std::invoke_result_t<Work &>>) {
          (*held)();
          outcome.answer.emplace(true);
        } else {
          outcome.answer.emplace((*held)());
        }
      } catch (...) {
        outcome.thrown = std::current_exception();
      }
      held.reset();
      sender(std::move(outcome));
    });

    // Always delivered, since every function given runs.
    auto outcome = co_await delivery;
    if (outcome->thrown) {
      std::rethrow_exception(outcome->thrown);
    }
    co_return std::move(*outcome->answer);
  }

private:
  struct State;

  void give(std::function<void()> work);

  Executor &executor_;
  std::unique_ptr<State> state_;
};
} // namespace desktop::base

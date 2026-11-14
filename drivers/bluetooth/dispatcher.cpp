/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sapphire's dispatcher on an executor
 *   Desktop Drivers
 **********************************************************/
#include "dispatcher.h"

#include <base/log.h>
#include <chrono>

namespace desktop::bluetooth {
Dispatcher::Dispatcher(base::Executor &executor)
    : executor_(executor), timer_(base::Timer::create()) {
  executor_.spawn(run());
}

// Tasks still posted are canceled, as pw_async asks of a dispatcher that goes away.
Dispatcher::~Dispatcher() {
  stopped_ = true;
  while (!tasks_.empty()) {
    auto &native = tasks_.front();
    tasks_.pop_front();
    native.dispatcher_ = nullptr;
    pw::async::Context context{this, &native.task_};
    native(context, pw::Status::Cancelled());
  }
}

void Dispatcher::PostAt(pw::async::Task &task, pw::chrono::SystemClock::time_point time) {
  auto &native = task.native_type();
  if (native.dispatcher_) {
    tasks_.remove(native);
  }
  native.due_ = time;
  native.dispatcher_ = this;

  // After every task due no later, so tasks posted for one time run in the order they were posted.
  auto previous = tasks_.before_begin();
  for (auto at = tasks_.begin(); (at != tasks_.end()) && (at->due_ <= time); ++at) {
    previous = at;
  }
  tasks_.insert_after(previous, native);
  if (&tasks_.front() == &native) {
    arm();
  }
}

bool Dispatcher::Cancel(pw::async::Task &task) {
  auto &native = task.native_type();
  if (native.dispatcher_ != this) {
    return false;
  }
  tasks_.remove(native);
  native.dispatcher_ = nullptr;
  return true;
}

void Dispatcher::arm() {
  auto wait = tasks_.front().due_ - now();
  timer_.setAfter(std::max(std::chrono::duration_cast<std::chrono::nanoseconds>(wait),
                           std::chrono::nanoseconds(0)));
}

base::Task Dispatcher::run() {
  while (!stopped_) {
    auto status = co_await base::Awaitable(executor_, timer_.handle());
    if (status != SystemCallError::kSuccess) {
      base::logError("Bluetooth's dispatcher stopped: waiting failed with %ld.",
                     static_cast<long>(status));
      co_return;
    }

    // Each task may post or cancel others, so the list is read again after every one.
    while (!stopped_ && !tasks_.empty() && (tasks_.front().due_ <= now())) {
      auto &native = tasks_.front();
      tasks_.pop_front();
      native.dispatcher_ = nullptr;
      pw::async::Context context{this, &native.task_};
      native(context, pw::OkStatus());
    }
    if (stopped_) {
      break;
    }
    if (!tasks_.empty()) {
      arm();
    } else {
      // A fired timer stays signaled until armed again, so with nothing posted it is armed far off,
      // which the next post replaces.
      timer_.setAfter(std::chrono::hours(24));
    }
  }
}
} // namespace desktop::bluetooth

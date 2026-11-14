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
  auto wasFirst = !tasks_.empty() && (&tasks_.front() == &native);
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
  if (wasFirst || (&tasks_.front() == &native)) {
    arm();
  }
}

bool Dispatcher::Cancel(pw::async::Task &task) {
  auto &native = task.native_type();
  if (native.dispatcher_ != this) {
    return false;
  }
  auto wasFirst = &tasks_.front() == &native;
  tasks_.remove(native);
  native.dispatcher_ = nullptr;
  // The timer was armed for this task, as it is for each HCI command's timeout until the command
  // completes, and would otherwise wake the driver for nothing.
  if (wasFirst) {
    arm();
  }
  return true;
}

// Arms the timer for the earliest task, or, with none posted, so that it never fires: a fired timer
// stays signaled until armed again.
void Dispatcher::arm() {
  if (tasks_.empty()) {
    timer_.set(base::kForever);
    return;
  }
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
    arm();
  }
}
} // namespace desktop::bluetooth

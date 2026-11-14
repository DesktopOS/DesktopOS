/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sapphire's dispatcher on an executor
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "pw_async/dispatcher.h"
#include "pw_async/task.h"
#include "pw_containers/intrusive_list.h"

#include <base/executor.h>
#include <base/timer.h>

namespace desktop::bluetooth {
// Runs Sapphire's tasks on the driver's executor, the thread its RPC and transport also run on, so
// Sapphire, which is not thread-safe, never runs on two at once. Posted tasks run in due order and,
// at one time, in posting order; one timer is armed for the earliest, and follows it as tasks are
// posted and canceled, so a canceled task wakes nothing.
class Dispatcher final : public pw::async::Dispatcher {
public:
  explicit Dispatcher(base::Executor &executor);
  ~Dispatcher() override;

  pw::chrono::SystemClock::time_point now() override { return pw::chrono::SystemClock::now(); }
  void Post(pw::async::Task &task) override { PostAt(task, now()); }
  void PostAt(pw::async::Task &task, pw::chrono::SystemClock::time_point time) override;
  bool Cancel(pw::async::Task &task) override;

private:
  using NativeTask = pw::async::backend::NativeTask;

  base::Task run();
  void arm();

  base::Executor &executor_;
  base::Timer timer_;
  pw::IntrusiveList<NativeTask> tasks_;
  bool stopped_ = false;
};
} // namespace desktop::bluetooth

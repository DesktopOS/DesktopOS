/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   pw_async's task, for the Bluetooth driver's dispatcher
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "pw_async/task_function.h"
#include "pw_chrono/system_clock.h"
#include "pw_containers/intrusive_list.h"

namespace desktop::bluetooth {
class Dispatcher;
}

namespace pw::async::backend {
// What a posted task needs: when it is due and the dispatcher holding it. pw_async_basic's task
// lets only its own dispatchers reach these, so the driver's dispatcher (drivers/bluetooth/
// dispatcher.h) has this instead. The build machine's tests use pw_async_basic's.
class NativeTask final : public IntrusiveList<NativeTask>::Item {
private:
  friend class ::pw::async::Task;
  friend class ::desktop::bluetooth::Dispatcher;

  NativeTask(::pw::async::Task &task) : task_(task) {}
  NativeTask(::pw::async::Task &task, TaskFunction &&function)
      : function_(std::move(function)), task_(task) {}
  void operator()(Context &context, Status status) { function_(context, status); }
  void set_function(TaskFunction &&function) { function_ = std::move(function); }

  TaskFunction function_ = nullptr;
  ::pw::async::Task &task_;
  chrono::SystemClock::time_point due_;
  Dispatcher *dispatcher_ = nullptr;
};

using NativeTaskHandle = NativeTask &;
} // namespace pw::async::backend

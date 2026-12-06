/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Taking Activity's readings
 *   Desktop Applications
 **********************************************************/
#pragma once
#include "model.h"
#include <base/async.h>
#include <base/delivery.h>
#include <base/executor.h>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <set>
#include <thread>

namespace desktop::activity {

// What a reading asks for besides the processors, memory, energy counters and GPUs, which it always
// reads: the processes, and the threads of those in `threadsOf`; the batteries and power adapter;
// the processor package; and the sensors, which waking devices to read makes dear, so for while
// they are shown (drivers/sensors.md).
struct Asked {
  bool processes = true;
  std::set<uint64_t> threadsOf;
  bool power = true;
  bool package = false;
  bool sensors = false;
};

// Takes readings on a thread of its own, since the statistics and power clients wait on each
// answer, and hands each to an executor, so what is on it carries on while a service is slow to
// answer. One reading at a time; asked again before answering, it takes the latest request. Used by
// Activity's window and by the bar's meters (services/meters.md), so both read alike.
class Reader {
public:
  Reader() = default;
  ~Reader() { stop(); }
  Reader(const Reader &) = delete;
  Reader &operator=(const Reader &) = delete;

  // Starts the thread, once.
  void start();

  // A reading of what `asked` asks for, delivered on `executor`'s thread, or nothing once stopped.
  base::Async<std::optional<Sample>> read(base::Executor &executor, Asked asked);

  // Drops a request not yet taken, and waits for one being read, whose answer is then dropped.
  // Idempotent.
  void stop();

private:
  struct Wanted {
    Asked asked;
    base::Delivery<Sample>::Sender sender;
  };

  void loop();
  static Sample take(const Asked &asked);

  std::mutex lock_;
  std::condition_variable wake_;
  bool stopping_ = false;
  std::optional<Wanted> wanted_;
  std::thread thread_;
};
} // namespace desktop::activity

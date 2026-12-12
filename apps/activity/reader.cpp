/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Taking Activity's readings
 *   Desktop Applications
 **********************************************************/
#include "reader.h"
#include <algorithm>
#include <utility>

namespace desktop::activity {

void Reader::start() {
  if (!thread_.joinable()) {
    thread_ = std::thread([this] { loop(); });
  }
}

base::Async<std::optional<Sample>> Reader::read(base::Executor &executor, Asked asked) {
  base::Delivery<Sample> delivery(executor);
  {
    std::lock_guard held(lock_);
    if (stopping_) {
      co_return std::nullopt;
    }
    wanted_ = Wanted{std::move(asked), delivery.sender()};
  }
  wake_.notify_one();
  co_return co_await delivery;
}

void Reader::stop() {
  {
    std::lock_guard held(lock_);
    stopping_ = true;
    wanted_.reset();
  }
  wake_.notify_one();
  if (thread_.joinable()) {
    thread_.join();
  }
}

void Reader::loop() {
  for (;;) {
    std::optional<Wanted> wanted;
    {
      std::unique_lock held(lock_);
      wake_.wait(held, [this] { return stopping_ || wanted_.has_value(); });
      if (stopping_) {
        return;
      }
      wanted = std::exchange(wanted_, std::nullopt);
    }
    wanted->sender(take(wanted->asked));
  }
}

// The processors first, since the processes are differenced against their uptime and a process
// read after it can only have run more.
Sample Reader::take(const Asked &asked) {
  Sample sample;
  stats::readProcessors(sample.processors, sample.upMicroseconds);
  stats::readMemory(sample.memory);
  if (asked.processes) {
    stats::readProcesses(sample.processes);
    for (auto process : asked.threadsOf) {
      std::vector<stats::Thread> threads;
      if (stats::readThreads(process, threads)) {
        sample.threads[process] = std::move(threads);
      }
    }
    // A guest's processes only while a monitor's threads are shown: asking wakes the guest.
    auto monitorShown = std::any_of(
        sample.processes.begin(), sample.processes.end(), [&](const stats::Process &process) {
          return process.name == "Monitor" && asked.threadsOf.contains(process.id);
        });
    if (monitorShown) {
      stats::readGuests(sample.guests);
    }
  }
  stats::readEnergy(sample.energy);
  stats::readGpus(sample.gpus);
  if (asked.power) {
    power::Status status;
    if (power::readStatus(status)) {
      sample.power = std::move(status);
    }
  }
  if (asked.package) {
    stats::readPackage(sample.package);
  }
  if (asked.sensors) {
    std::vector<stats::SensorDevice> sensors;
    if (stats::readSensors(sensors)) {
      sample.sensors = std::move(sensors);
    }
  }
  return sample;
}
} // namespace desktop::activity

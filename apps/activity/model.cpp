/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Activity shows
 *   Desktop Applications
 **********************************************************/
#include "model.h"
#include <algorithm>
#include <text.h>
#include <unordered_map>
#include <utility>

namespace desktop::activity {
namespace {

// `part` of `whole`, kept from 0 to 1, since counters read a moment apart can overshoot.
float fraction(double part, double whole) {
  return whole > 0 ? static_cast<float>(std::clamp(part / whole, 0.0, 1.0)) : 0.0f;
}

// How far a counter went, or nothing if it went backwards, as corrections for work in progress can
// make it.
uint64_t advance(uint64_t before, uint64_t after) { return after > before ? after - before : 0; }
} // namespace

void History::add(float value) {
  values_.push_back(value);
  if (values_.size() > kHistory) {
    values_.erase(values_.begin(), values_.end() - kHistory);
  }
}

float History::highest() const {
  return values_.empty() ? 0.0f : *std::max_element(values_.begin(), values_.end());
}

void Model::add(Sample sample) {
  auto previous = std::move(latest_);
  latest_ = std::move(sample);
  ++readings_;
  const auto &next = latest_;
  auto elapsed = readings_ > 1 ? advance(previous.upMicroseconds, next.upMicroseconds) : 0;
  processorsFrom(previous, next, elapsed);
  processesFrom(previous, next, elapsed);

  auto summary = stats::text::summarise(next.memory);
  used_.add(
      fraction(static_cast<double>(summary.usedBytes), static_cast<double>(summary.totalBytes)));
  cache_.add(
      fraction(static_cast<double>(summary.cachedBytes), static_cast<double>(summary.totalBytes)));

  energyFrom(previous, next);
  packageFrom(previous, next);
  sensorsFrom(next);
  batteries_.clear();
  if (next.power) {
    for (const auto &battery : next.power->batteries) {
      if (battery.installed) {
        batteries_.push_back({battery, batteryWatts(battery)});
      }
    }
  }
  if (!batteries_.empty()) {
    battery_.add(batteries_.front().watts.value_or(0));
  }
  gpusFrom(previous, next);
}

// Each processor's busy time is the interval less its idle time, and every processor's is their
// sum over the interval times their number.
void Model::processorsFrom(const Sample &previous, const Sample &next, uint64_t elapsed) {
  std::vector<ProcessorUse> made;
  uint64_t busy = 0;
  uint64_t calls = 0;
  for (const auto &processor : next.processors) {
    ProcessorUse use{processor.number, 0, processor.performanceState, {}};
    for (const auto &before : processors_) {
      if (before.number == processor.number) {
        use.history = before.history;
      }
    }
    for (const auto &before : previous.processors) {
      if (before.number != processor.number || !elapsed) {
        continue;
      }
      auto idle = advance(before.idleMicroseconds, processor.idleMicroseconds);
      auto working = elapsed - std::min(idle, elapsed);
      use.busy = fraction(static_cast<double>(working), static_cast<double>(elapsed));
      busy += working;
      calls += advance(before.ipiCalls, processor.ipiCalls);
    }
    use.history.add(use.busy);
    made.push_back(std::move(use));
  }
  processors_ = std::move(made);
  busy_.add(fraction(static_cast<double>(busy),
                     static_cast<double>(elapsed) * static_cast<double>(next.processors.size())));
  interrupts_ =
      elapsed ? static_cast<float>(static_cast<double>(calls) * 1e6 / static_cast<double>(elapsed))
              : 0.0f;
}

// A process's share is the processor time it used in the interval over the interval, as `top`
// counts it, so one processor busy throughout is 1 and the shares add up to how busy the processors
// were times their number. A process first seen in this reading has none, since what it used before
// it was seen is not known to fall in the interval.
void Model::processesFrom(const Sample &previous, const Sample &next, uint64_t elapsed) {
  const auto interval = static_cast<double>(elapsed);
  const auto processors = static_cast<double>(std::max<size_t>(1, next.processors.size()));
  std::unordered_map<uint64_t, uint64_t> before;
  for (const auto &process : previous.processes) {
    before[process.id] = process.processorMicroseconds;
  }
  processes_.clear();
  threadCount_ = 0;
  for (const auto &process : next.processes) {
    if (!process.system && process.state != stats::Lifecycle::kRunning) {
      continue;
    }
    ProcessUse use{process, std::nullopt};
    if (auto found = before.find(process.id); found != before.end() && elapsed) {
      // Kept to every processor's time, which fraction() does for the part of it.
      auto used = static_cast<double>(advance(found->second, process.processorMicroseconds));
      use.share = fraction(used, interval * processors) * static_cast<float>(processors);
    }
    threadCount_ += process.threads;
    processes_.push_back(std::move(use));
  }

  threads_.clear();
  for (const auto &[process, threads] : next.threads) {
    std::unordered_map<uint64_t, uint64_t> earlier;
    if (auto found = previous.threads.find(process); found != previous.threads.end()) {
      for (const auto &thread : found->second) {
        earlier[thread.id] = thread.processorMicroseconds;
      }
    }
    auto &uses = threads_[process];
    for (const auto &thread : threads) {
      ThreadUse use{thread, std::nullopt};
      if (auto found = earlier.find(thread.id); found != earlier.end() && elapsed) {
        use.share = fraction(
            static_cast<double>(advance(found->second, thread.processorMicroseconds)), interval);
      }
      uses.push_back(std::move(use));
    }
  }

  // A guest's processes by Linux's own count of their time, which stands still while it is paused.
  guestProcesses_.clear();
  for (const auto &guest : next.guests) {
    std::unordered_map<uint32_t, uint64_t> earlier;
    for (const auto &before : previous.guests) {
      if (before.worker == guest.worker) {
        for (const auto &process : before.processes) {
          earlier[process.id] = process.processorMicroseconds;
        }
      }
    }
    auto &uses = guestProcesses_[guest.worker];
    auto processors = std::max<uint32_t>(guest.processors, 1);
    for (const auto &process : guest.processes) {
      GuestProcessUse use{process, std::nullopt};
      if (auto found = earlier.find(process.id); found != earlier.end() && elapsed) {
        auto used = static_cast<double>(advance(found->second, process.processorMicroseconds));
        use.share = fraction(used, interval * processors) * static_cast<float>(processors);
      }
      uses.push_back(std::move(use));
    }
  }
}

const stats::Guest *Model::guestOf(uint64_t process) const {
  for (const auto &guest : latest_.guests) {
    if (guest.worker == process) {
      return &guest;
    }
  }
  return nullptr;
}

const std::vector<GuestProcessUse> *Model::guestProcessesOf(uint64_t process) const {
  auto found = guestProcesses_.find(process);
  return found == guestProcesses_.end() ? nullptr : &found->second;
}

const std::vector<ThreadUse> *Model::threadsOf(uint64_t process) const {
  auto found = threads_.find(process);
  return found == threads_.end() ? nullptr : &found->second;
}

// Energy over the time between the counters' own readings: microjoules over microseconds is watts.
void Model::energyFrom(const Sample &previous, const Sample &next) {
  packageWatts_.reset();
  coreWatts_.clear();
  partWatts_ = {};
  const auto &before = previous.energy;
  const auto &after = next.energy;
  if (!before.available || !after.available || after.upMicroseconds <= before.upMicroseconds) {
    return;
  }
  auto elapsed = static_cast<double>(after.upMicroseconds - before.upMicroseconds);
  auto drawn = [&](uint64_t from, uint64_t to) {
    return static_cast<float>(static_cast<double>(advance(from, to)) / elapsed);
  };
  packageWatts_ = drawn(before.packageMicrojoules, after.packageMicrojoules);
  package_.add(*packageWatts_);
  if (before.cores.size() == after.cores.size()) {
    for (size_t index = 0; index < after.cores.size(); ++index) {
      coreWatts_.push_back(drawn(before.cores[index].microjoules, after.cores[index].microjoules));
    }
  }
  auto part = [&](const std::optional<uint64_t> &from, const std::optional<uint64_t> &to) {
    return (from && to) ? std::optional(drawn(*from, *to)) : std::nullopt;
  };
  partWatts_ = {.cores = part(before.coresMicrojoules, after.coresMicrojoules),
                .graphics = part(before.graphicsMicrojoules, after.graphicsMicrojoules),
                .memory = part(before.memoryMicrojoules, after.memoryMicrojoules),
                .platform = part(before.platformMicrojoules, after.platformMicrojoules)};
}

// Over the time between the package's own readings. A state first listed in this one had not been
// entered before, so all its time is the interval's.
void Model::packageFrom(const Sample &previous, const Sample &next) {
  packageUse_.reset();
  const auto &before = previous.package;
  const auto &after = next.package;
  if (!before.available || !after.available || after.upMicroseconds <= before.upMicroseconds) {
    return;
  }
  auto elapsed = static_cast<double>(after.upMicroseconds - before.upMicroseconds);
  PackageUse use;
  if (before.info.known & after.info.known & kPackageThrottledTime) {
    use.heldBack = fraction(static_cast<double>(advance(before.info.throttledMicroseconds,
                                                        after.info.throttledMicroseconds)),
                            elapsed);
  }
  for (uint32_t index = 0; index < after.info.idleStateCount; ++index) {
    const auto &state = after.info.idleStates[index];
    uint64_t earlier = 0;
    for (uint32_t at = 0; at < before.info.idleStateCount; ++at) {
      if (before.info.idleStates[at].state == state.state) {
        earlier = before.info.idleStates[at].microseconds;
      }
    }
    use.idleStates.push_back(
        {state.state,
         fraction(static_cast<double>(advance(earlier, state.microseconds)), elapsed)});
  }
  packageUse_ = std::move(use);
}

// A reading that did not ask for the sensors leaves what they last read and ends their histories,
// whose values are an interval apart.
void Model::sensorsFrom(const Sample &next) {
  if (!next.sensors) {
    if (sensors_) {
      for (auto &device : *sensors_) {
        for (auto &sensor : device.sensors) {
          sensor.history = {};
        }
      }
    }
    return;
  }
  auto previous = std::exchange(sensors_, std::nullopt).value_or(std::vector<SensorDeviceUse>());
  std::vector<SensorDeviceUse> made;
  for (const auto &device : *next.sensors) {
    SensorDeviceUse use{device.name, device.device, {}};
    auto before = std::ranges::find(previous, device.name, &SensorDeviceUse::name);
    for (const auto &reading : device.readings) {
      SensorUse sensor{reading, reading.value, reading.value, {}};
      if (before != previous.end()) {
        for (const auto &earlier : before->sensors) {
          if (earlier.reading.name == reading.name) {
            sensor.lowest = std::min(earlier.lowest, reading.value);
            sensor.highest = std::max(earlier.highest, reading.value);
            sensor.history = earlier.history;
          }
        }
      }
      auto thousandths = (reading.kind == stats::SensorKind::kTemperature) ||
                         (reading.kind == stats::SensorKind::kPower);
      sensor.history.add(static_cast<float>(reading.value) / (thousandths ? 1000.0f : 1.0f));
      use.sensors.push_back(std::move(sensor));
    }
    made.push_back(std::move(use));
  }
  sensors_ = std::move(made);
}

// Each GPU's rings are differenced against the uptimes its two readings were taken at.
void Model::gpusFrom(const Sample &previous, const Sample &next) {
  std::vector<GpuUse> made;
  for (const auto &gpu : next.gpus) {
    GpuUse use{gpu, std::nullopt, {}, {}, {}};
    for (const auto &before : gpus_) {
      if (before.gpu.name == gpu.name) {
        use.history = before.history;
      }
    }
    const stats::Gpu *earlier = nullptr;
    for (const auto &before : previous.gpus) {
      if (before.name == gpu.name && before.reports) {
        earlier = &before;
      }
    }
    if (gpu.reports) {
      auto elapsed = earlier ? advance(earlier->upMicroseconds, gpu.upMicroseconds) : 0;
      std::map<std::string, GpuUse::Program> programs;
      std::optional<float> graphics;
      for (const auto &ring : gpu.rings) {
        GpuUse::Ring shown{ring.name, ring.pending, 0};
        const stats::GpuRing *was = nullptr;
        if (earlier) {
          for (const auto &candidate : earlier->rings) {
            if (candidate.name == ring.name) {
              was = &candidate;
            }
          }
        }
        if (was && elapsed) {
          shown.busy = fraction(
              static_cast<double>(advance(was->workMicroseconds(), ring.workMicroseconds())),
              static_cast<double>(elapsed));
        }
        if (ring.name == "graphics ring") {
          graphics = shown.busy;
        }
        for (const auto &work : ring.work) {
          auto &program = programs[work.application];
          program.name = programName(work.application);
          program.microseconds += work.microseconds;
          program.submissions += work.submissions;
          if (!was || !elapsed) {
            continue;
          }
          for (const auto &old : was->work) {
            if (old.application == work.application) {
              program.share +=
                  fraction(static_cast<double>(advance(old.microseconds, work.microseconds)),
                           static_cast<double>(elapsed));
            }
          }
        }
        use.rings.push_back(std::move(shown));
      }
      if (gpu.busy >= 0) {
        use.busy = static_cast<float>(std::min(gpu.busy, 100)) / 100.0f;
      } else if (earlier && elapsed) {
        use.busy = graphics.value_or(0);
      }
      for (auto &[application, program] : programs) {
        program.share = std::min(program.share, 1.0f);
        use.programs.push_back(std::move(program));
      }
      std::stable_sort(use.programs.begin(), use.programs.end(),
                       [](const GpuUse::Program &a, const GpuUse::Program &b) {
                         return a.share != b.share ? a.share > b.share
                                                   : a.microseconds > b.microseconds;
                       });
      use.history.add(use.busy.value_or(0));
    }
    made.push_back(std::move(use));
  }
  gpus_ = std::move(made);
}

std::optional<float> batteryWatts(const power::Battery &battery) {
  if (!battery.rate) {
    return std::nullopt;
  }
  if (battery.milliwattHours) {
    return static_cast<float>(battery.rate) / 1000.0f;
  }
  if (!battery.voltage) {
    return std::nullopt;
  }
  return static_cast<float>(static_cast<double>(battery.rate) * battery.voltage / 1e6);
}

std::optional<float> wattHours(const power::Battery &battery, uint32_t figure) {
  if (battery.milliwattHours) {
    return static_cast<float>(figure) / 1000.0f;
  }
  if (!battery.voltage) {
    return std::nullopt;
  }
  return static_cast<float>(static_cast<double>(figure) * battery.voltage / 1e6);
}

std::string programName(const std::string &application) {
  if (application.empty()) {
    return "the driver";
  }
  auto slash = application.rfind('/');
  return slash != std::string::npos && slash + 1 < application.size()
             ? application.substr(slash + 1)
             : application;
}
} // namespace desktop::activity

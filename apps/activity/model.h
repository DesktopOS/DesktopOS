/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Activity shows
 *   Desktop Applications
 **********************************************************/
#pragma once
#include <base/power.h>
#include <base/stats.h>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

// What Activity shows, worked out from the readings it takes: the shares of time and the rates that
// two readings in a row give, and the histories its graphs draw. Nothing here reads a service, so
// it is tested on the build machine. See apps/activity/README.md.
namespace desktop::activity {

// How many readings a history keeps, which a graph draws across its width.
inline constexpr size_t kHistory = 60;

// One reading of everything Activity shows, as the services gave it.
struct Sample {
  // The uptime the processors were read at, which the processes' times are differenced against.
  uint64_t upMicroseconds = 0;
  std::vector<stats::Processor> processors;
  stats::Memory memory;
  std::vector<stats::Process> processes;

  // The threads of the processes whose threads are shown, by process. A process missing here was
  // not asked about, or ended before it could be.
  std::map<uint64_t, std::vector<stats::Thread>> threads;

  // The guests, when the threads of a guest's monitor are shown.
  std::vector<stats::Guest> guests;
  stats::Energy energy;
  std::vector<stats::Gpu> gpus;

  // None where there is no power service.
  std::optional<power::Status> power;

  // Unavailable, and none, in a reading that did not ask for them.
  stats::Package package;
  std::optional<std::vector<stats::SensorDevice>> sensors;
};

// The latest values of something, oldest first, the most kHistory of them.
class History {
public:
  void add(float value);
  const std::vector<float> &values() const { return values_; }
  bool empty() const { return values_.empty(); }
  float latest() const { return values_.empty() ? 0.0f : values_.back(); }
  float highest() const;

private:
  std::vector<float> values_;
};

// One processor over the last interval: how much of it was busy, from 0 to 1, and the performance
// state it last asked for, or kNoPerformanceState.
inline constexpr uint32_t kNoPerformanceState = 0xffffffff;
struct ProcessorUse {
  uint32_t number = 0;
  float busy = 0;
  uint32_t performanceState = kNoPerformanceState;
  History history;
};

// A process or thread as the latest reading had it, and its share of the last interval as one
// processor's time, which a process or thread first seen in that reading has none of. One processor
// busy throughout is 1, so a process running on several at once has more, up to their number; a
// thread runs on one at a time, so it has from 0 to 1.
struct ProcessUse {
  stats::Process process;
  std::optional<float> share;
};
struct ThreadUse {
  stats::Thread thread;
  std::optional<float> share;
};

// A process in a guest, as ProcessUse is, with its share counted by Linux.
struct GuestProcessUse {
  stats::GuestProcess process;
  std::optional<float> share;
};

// One GPU and what its driver reports: how busy it was over the last interval, from 0 to 1, by its
// firmware's count where it keeps one and otherwise by the work its graphics ring retired; each
// ring's share of that interval; and each program's, summed over the rings, busiest first.
struct GpuUse {
  stats::Gpu gpu;
  std::optional<float> busy;
  History history;

  struct Ring {
    std::string name;
    uint32_t pending = 0;
    float busy = 0;
  };
  std::vector<Ring> rings;

  struct Program {
    // As the driver names it, without its directory, or "the driver" for its own work.
    std::string name;
    float share = 0;
    uint64_t microseconds = 0;
    uint64_t submissions = 0;
  };
  std::vector<Program> programs;
};

// A battery as the latest reading had it, and the watts it charges or discharges at, where the
// firmware gives a rate that converts.
struct BatteryUse {
  power::Battery battery;
  std::optional<float> watts;
};

// The watts drawn by the parts of the machine the processor counts apart from its package, each
// none where it does not count it. The platform is the whole machine, as its power supply sees it.
struct PartWatts {
  std::optional<float> cores, graphics, memory, platform;
};

// The processor package over the last interval, as shares from 0 to 1: how long its power limits
// held it back, where it counts that, and how long it was in each idle state, shallowest first.
struct PackageUse {
  std::optional<float> heldBack;

  struct IdleState {
    uint32_t state = 0;
    float share = 0;
  };
  std::vector<IdleState> idleStates;
};

// A sensor's latest reading; the least and most it has read, over the readings that asked for the
// sensors; and its values, in degrees Celsius for a temperature, since the last one that did not.
struct SensorUse {
  stats::SensorReading reading;
  int64_t lowest = 0;
  int64_t highest = 0;
  History history;
};
struct SensorDeviceUse {
  // As stats::SensorDevice has them.
  std::string name;
  std::string device;
  std::vector<SensorUse> sensors;
};

class Model {
public:
  // Takes a new reading. Shares and rates are over the time since the one before it.
  void add(Sample sample);

  // Whether there have been two readings, so shares and rates mean something.
  bool ready() const { return readings_ >= 2; }
  const Sample &latest() const { return latest_; }

  // ---- Processors ----

  // How busy every processor was, from 0 to 1, and each one.
  float busy() const { return busy_.latest(); }
  const History &busyHistory() const { return busy_; }
  const std::vector<ProcessorUse> &processors() const { return processors_; }

  // Calls processors had one another run by interrupt, per second.
  float interrupts() const { return interrupts_; }

  // ---- Processes ----

  // The running processes and the kernel, as the latest reading listed them.
  const std::vector<ProcessUse> &processes() const { return processes_; }
  const std::vector<ThreadUse> *threadsOf(uint64_t process) const;

  // The guest a process runs as its monitor, and Linux's processes there, while its threads are
  // shown.
  const stats::Guest *guestOf(uint64_t process) const;
  const std::vector<GuestProcessUse> *guestProcessesOf(uint64_t process) const;
  size_t threadCount() const { return threadCount_; }

  // ---- Memory ----

  // In use and cache, from 0 to 1 of the total.
  const History &usedHistory() const { return used_; }
  const History &cacheHistory() const { return cache_; }

  // ---- Power ----

  // The processor package's draw, and each core's, in watts, where the processor counts its
  // energy.
  std::optional<float> packageWatts() const { return packageWatts_; }
  const History &packageHistory() const { return package_; }
  const std::vector<float> &coreWatts() const { return coreWatts_; }
  const PartWatts &partWatts() const { return partWatts_; }

  // None until two readings in a row have the package.
  const std::optional<PackageUse> &packageUse() const { return packageUse_; }

  const std::vector<BatteryUse> &batteries() const { return batteries_; }

  // The first battery's rate, charging or discharging, in watts.
  const History &batteryHistory() const { return battery_; }

  // ---- Sensors ----

  // None until a reading has asked for them.
  const std::optional<std::vector<SensorDeviceUse>> &sensors() const { return sensors_; }

  // ---- GPUs ----

  const std::vector<GpuUse> &gpus() const { return gpus_; }

private:
  void processorsFrom(const Sample &previous, const Sample &next, uint64_t elapsed);
  void processesFrom(const Sample &previous, const Sample &next, uint64_t elapsed);
  void energyFrom(const Sample &previous, const Sample &next);
  void packageFrom(const Sample &previous, const Sample &next);
  void sensorsFrom(const Sample &next);
  void gpusFrom(const Sample &previous, const Sample &next);

  size_t readings_ = 0;
  Sample latest_;

  History busy_;
  std::vector<ProcessorUse> processors_;
  float interrupts_ = 0;

  std::vector<ProcessUse> processes_;
  std::map<uint64_t, std::vector<ThreadUse>> threads_;
  std::map<uint64_t, std::vector<GuestProcessUse>> guestProcesses_;
  size_t threadCount_ = 0;

  History used_, cache_;

  std::optional<float> packageWatts_;
  History package_;
  std::vector<float> coreWatts_;
  PartWatts partWatts_;
  std::optional<PackageUse> packageUse_;
  std::vector<BatteryUse> batteries_;
  History battery_;

  std::optional<std::vector<SensorDeviceUse>> sensors_;

  std::vector<GpuUse> gpus_;
};

// The watts a battery charges or discharges at, from its rate: milliwatts, or milliamps by its
// voltage. None when the firmware gives no rate, or milliamps without a voltage.
std::optional<float> batteryWatts(const power::Battery &battery);

// A battery's figure, its remaining or last full charge, in watt-hours, where it converts.
std::optional<float> wattHours(const power::Battery &battery, uint32_t figure);

// A program's name as the GPU driver gives it, without its directory, or "the driver" for none.
std::string programName(const std::string &application);
} // namespace desktop::activity

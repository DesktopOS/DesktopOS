/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Rendering what the machine says
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace desktop::stats::text {
namespace {

constexpr uint64_t kMicrosecondsPerSecond = 1000000;

// A value divided by a divisor, as a whole part and tenths.
//
// Integer arithmetic throughout, so the output does not depend on the floating-point rounding mode.
// The remainder is taken before multiplying, so nothing can overflow for any divisor.
struct Scaled {
  uint64_t whole;
  uint64_t tenths;
};

Scaled scale(uint64_t value, uint64_t divisor) {
  Scaled result = {value / divisor, ((value % divisor) * 10 + (divisor / 2)) / divisor};
  if (result.tenths > 9) {
    ++result.whole;
    result.tenths = 0;
  }

  return result;
}

std::string scaled(uint64_t value, uint64_t divisor, const char *unit) {
  auto amount = scale(value, divisor);

  char buffer[64];
  if (amount.whole < 100) {
    snprintf(buffer, sizeof(buffer), "%llu.%llu %s", static_cast<unsigned long long>(amount.whole),
             static_cast<unsigned long long>(amount.tenths), unit);
  } else {
    snprintf(buffer, sizeof(buffer), "%llu %s", static_cast<unsigned long long>(amount.whole),
             unit);
  }

  return buffer;
}

std::string decimal(uint64_t value) {
  char buffer[32];
  snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(value));
  return buffer;
}

// Whether `name` starts with `prefix` at a component boundary, so "cpu" matches "cpu.0.idle" but
// not "cpuset".
bool underPrefix(const std::string &name, const char *prefix) {
  if (!prefix || !*prefix) {
    return true;
  }

  auto length = strlen(prefix);
  if (name.compare(0, length, prefix) != 0) {
    return false;
  }

  return (name.size() == length) || (name[length] == '.');
}

// A name's first component, which decides what must be read to answer it.
std::string firstComponent(const char *name) {
  if (!name) {
    return {};
  }

  const auto *dot = strchr(name, '.');
  return dot ? std::string(name, static_cast<size_t>(dot - name)) : std::string(name);
}

// The index in a name like "cpu.1.idle", and the remainder after it. False if the component is not
// a number.
bool indexedName(const char *name, const char *group, size_t &index, std::string &rest) {
  auto length = strlen(group);
  if ((strncmp(name, group, length) != 0) || (name[length] != '.')) {
    return false;
  }

  const auto *digits = name + length + 1;
  if (!*digits) {
    return false;
  }

  char *end = nullptr;
  auto value = strtoull(digits, &end, 10);
  if ((end == digits) || (*end != '.')) {
    return false;
  }

  index = static_cast<size_t>(value);
  rest = end + 1;
  return true;
}

// How much of a processor's time was not idle.
uint64_t busyMicroseconds(const Processor &processor, uint64_t upMicroseconds) {
  return (upMicroseconds > processor.idleMicroseconds)
             ? (upMicroseconds - processor.idleMicroseconds)
             : 0;
}

// One name outside any list.
struct Named {
  const char *name;
  std::string (*read)(const Snapshot &from);
};

constexpr Named kNames[] = {
    {"machine.uptime", [](const Snapshot &from) { return decimal(from.upMicroseconds); }},
    {"machine.processors", [](const Snapshot &from) { return decimal(from.processors.size()); }},
    {"memory.total",
     [](const Snapshot &from) { return decimal(summarise(from.memory).totalBytes); }},
    {"memory.used", [](const Snapshot &from) { return decimal(summarise(from.memory).usedBytes); }},
    {"memory.free", [](const Snapshot &from) { return decimal(summarise(from.memory).freeBytes); }},
    {"memory.cached",
     [](const Snapshot &from) { return decimal(summarise(from.memory).cachedBytes); }},
    {"memory.dirty",
     [](const Snapshot &from) { return decimal(summarise(from.memory).dirtyBytes); }},
    {"memory.lazy", [](const Snapshot &from) { return decimal(summarise(from.memory).lazyBytes); }},
    {"memory.kernel",
     [](const Snapshot &from) { return decimal(summarise(from.memory).kernelBytes); }},
    {"memory.kernel.heap",
     [](const Snapshot &from) { return decimal(summarise(from.memory).heapBytes); }},
    {"memory.kernel.heap.used",
     [](const Snapshot &from) { return decimal(summarise(from.memory).heapInUseBytes); }},
    {"memory.kernel.stacks",
     [](const Snapshot &from) { return decimal(summarise(from.memory).stackBytes); }},
    {"memory.kernel.tables",
     [](const Snapshot &from) { return decimal(summarise(from.memory).tableBytes); }},
    {"memory.kernel.devices",
     [](const Snapshot &from) { return decimal(summarise(from.memory).deviceBytes); }},
    {"memory.reserved",
     [](const Snapshot &from) { return decimal(summarise(from.memory).reservedBytes); }},
    {"memory.pagesize", [](const Snapshot &from) { return decimal(from.memory.pageSize); }},
    {"memory.pressure",
     [](const Snapshot &from) { return std::string(pressureName(from.memory.pressure)); }},
    {"memory.reclaims", [](const Snapshot &from) { return decimal(from.memory.faultReclaims); }},
    {"memory.compressed",
     [](const Snapshot &from) { return decimal(summarise(from.memory).compressedBytes); }},
    {"memory.store",
     [](const Snapshot &from) { return decimal(summarise(from.memory).storeBytes); }},
    {"memory.compressions", [](const Snapshot &from) { return decimal(from.memory.compressions); }},
    {"memory.decompressions",
     [](const Snapshot &from) { return decimal(from.memory.decompressions); }},
    {"memory.decompressions.quick",
     [](const Snapshot &from) { return decimal(from.memory.quickDecompressions); }},
    {"memory.incompressible",
     [](const Snapshot &from) { return decimal(from.memory.incompressiblePages); }},
    {"memory.drops", [](const Snapshot &from) { return decimal(from.memory.drops); }},
    {"memory.refetches.quick",
     [](const Snapshot &from) { return decimal(from.memory.quickRefetches); }},
    {"memory.unattributed",
     [](const Snapshot &from) {
       return decimal(from.memory.unattributedPages * from.memory.pageSize);
     }},
    {"process.count", [](const Snapshot &from) { return decimal(from.processes.size()); }},
    {"mount.count", [](const Snapshot &from) { return decimal(from.mounts.size()); }},
    {"device.count", [](const Snapshot &from) { return decimal(from.devices.size()); }},
    {"net.interface.count",
     [](const Snapshot &from) { return decimal(from.network.interfaces.size()); }},
    {"guest.count", [](const Snapshot &from) { return decimal(from.guests.size()); }},
    {"allocator.pagesize", [](const Snapshot &from) { return decimal(from.allocator.pageSize); }},
    {"allocator.regions",
     [](const Snapshot &from) { return decimal(from.allocator.regions.size()); }},
    {"allocator.magazine",
     [](const Snapshot &from) {
       return decimal(from.allocator.magazinePages * from.allocator.pageSize);
     }},
    {"allocator.pool.total",
     [](const Snapshot &from) {
       return decimal(from.allocator.pool.pages * from.allocator.pageSize);
     }},
    {"allocator.pool.free",
     [](const Snapshot &from) {
       return decimal(from.allocator.pool.freePages * from.allocator.pageSize);
     }},
};

// One name within a list: the same table, with the element passed in.
struct NamedProcessor {
  const char *name;
  std::string (*read)(const Processor &of, uint64_t upMicroseconds);
};

constexpr NamedProcessor kProcessorNames[] = {
    {"number", [](const Processor &of, uint64_t) { return decimal(of.number); }},
    {"idle", [](const Processor &of, uint64_t) { return decimal(of.idleMicroseconds); }},
    {"busy", [](const Processor &of, uint64_t up) { return decimal(busyMicroseconds(of, up)); }},
    {"running",
     [](const Processor &of, uint64_t) { return decimal(of.idle ? 0 : of.runningProcessId); }},
    {"ipis", [](const Processor &of, uint64_t) { return decimal(of.ipiCalls); }},
};

// A processor's kind and power-state figures: on a hybrid machine, kind (big or little) and
// capacity; if it chooses its own frequency, hwp.minimum, hwp.maximum and hwp.preference, which it
// was asked for, and hwp.highest and hwp.guaranteed, which it offers now, each with .changed, 1 if
// it has moved since boot; if it counts its cycles, cycles.active, cycles.reference and
// cycles.megahertz, the reference cycles' rate; if it was given performance states, pstate and
// pstateN.time; and its idle states, as many as it used: stateN.entries and stateN.time.
std::vector<std::pair<std::string, std::string>> powerStateValues(const Processor &of) {
  std::vector<std::pair<std::string, std::string>> values;
  if (of.coreKind != SystemCoreKind::kUnknown) {
    values.emplace_back("kind", (of.coreKind == SystemCoreKind::kBig) ? "big" : "little");
    values.emplace_back("capacity", decimal(of.capacity));
  }
  if (of.hardwareRequest) {
    values.emplace_back("hwp.minimum", decimal(of.hardwareRequest & 0xff));
    values.emplace_back("hwp.maximum", decimal((of.hardwareRequest >> 8) & 0xff));
    values.emplace_back("hwp.preference", decimal(of.hardwareRequest >> 24));
  }
  if (of.levels) {
    values.emplace_back("hwp.highest", decimal(of.levels->highest));
    values.emplace_back("hwp.highest.changed", of.levels->highestChanged ? "1" : "0");
    values.emplace_back("hwp.guaranteed", decimal(of.levels->guaranteed));
    values.emplace_back("hwp.guaranteed.changed", of.levels->guaranteedChanged ? "1" : "0");
  }
  if (of.referenceMegahertz) {
    values.emplace_back("cycles.active", decimal(of.activeCycles));
    values.emplace_back("cycles.reference", decimal(of.referenceCycles));
    values.emplace_back("cycles.megahertz", decimal(of.referenceMegahertz));
  }
  if (of.performanceState != 0xffffffff) {
    values.emplace_back("pstate", decimal(of.performanceState));
    for (size_t state = 0; state < of.performanceStateMicroseconds.size(); ++state) {
      values.emplace_back("pstate" + decimal(state) + ".time",
                          decimal(of.performanceStateMicroseconds[state]));
    }
  }
  for (size_t state = 0; state < of.idleStateEntries.size(); ++state) {
    auto prefix = "state" + decimal(state) + ".";
    values.emplace_back(prefix + "entries", decimal(of.idleStateEntries[state]));
    values.emplace_back(
        prefix + "time",
        decimal(of.idleStateMicroseconds.size() > state ? of.idleStateMicroseconds[state] : 0));
  }
  return values;
}

// The energy counters' figures, in microjoules since boot: energy.package, then energy.cores,
// energy.graphics, energy.memory and energy.platform where the processor counts them, then per core
// energy.core.N.processor and energy.core.N.total. None where the processor has no counters, rather
// than zeros that would read as a measurement.
std::vector<std::pair<std::string, std::string>> energyValues(const Energy &of) {
  std::vector<std::pair<std::string, std::string>> values;
  if (!of.available) {
    return values;
  }
  values.emplace_back("energy.package", decimal(of.packageMicrojoules));
  for (const auto &[name, figure] : {std::pair{"energy.cores", &of.coresMicrojoules},
                                     std::pair{"energy.graphics", &of.graphicsMicrojoules},
                                     std::pair{"energy.memory", &of.memoryMicrojoules},
                                     std::pair{"energy.platform", &of.platformMicrojoules}}) {
    if (*figure) {
      values.emplace_back(name, decimal(**figure));
    }
  }
  for (size_t index = 0; index < of.cores.size(); ++index) {
    auto prefix = "energy.core." + decimal(index) + ".";
    values.emplace_back(prefix + "processor", decimal(of.cores[index].processor));
    values.emplace_back(prefix + "total", decimal(of.cores[index].microjoules));
  }
  return values;
}

// What each GPU's driver reports: gpu.N.name, .driver and .device for every GPU, and where the
// driver gives a reading, the clocks in MHz (clock.graphics, clock.fabric), the firmware's busy
// percent where it has one, whether the graphics engine is on, and per ring gpu.N.ring.M.name,
// .pending, .idle, and .submissions and .time summed over its programs, then per program
// gpu.N.ring.M.program.K.name, .submissions and .time. Times are microseconds since the driver
// started.
std::vector<std::pair<std::string, std::string>> gpuValues(const std::vector<Gpu> &of) {
  std::vector<std::pair<std::string, std::string>> values;
  for (size_t index = 0; index < of.size(); ++index) {
    const auto &gpu = of[index];
    auto prefix = "gpu." + decimal(index) + ".";
    values.emplace_back(prefix + "name", gpu.name);
    values.emplace_back(prefix + "driver", gpu.driver);
    values.emplace_back(prefix + "device", gpu.device);
    if (!gpu.reports) {
      continue;
    }
    values.emplace_back(prefix + "clock.graphics", decimal(gpu.graphicsClock));
    values.emplace_back(prefix + "clock.fabric", decimal(gpu.fabricClock));
    if (gpu.busy >= 0) {
      values.emplace_back(prefix + "busy", decimal(static_cast<uint64_t>(gpu.busy)));
    }
    values.emplace_back(prefix + "on", gpu.graphicsOn ? "1" : "0");
    for (size_t at = 0; at < gpu.rings.size(); ++at) {
      const auto &ring = gpu.rings[at];
      auto ringPrefix = prefix + "ring." + decimal(at) + ".";
      uint64_t submissions = 0;
      for (const auto &work : ring.work) {
        submissions += work.submissions;
      }
      values.emplace_back(ringPrefix + "name", ring.name);
      values.emplace_back(ringPrefix + "pending", decimal(ring.pending));
      values.emplace_back(ringPrefix + "idle", decimal(ring.idleMicroseconds));
      values.emplace_back(ringPrefix + "submissions", decimal(submissions));
      values.emplace_back(ringPrefix + "time", decimal(ring.workMicroseconds()));
      for (size_t program = 0; program < ring.work.size(); ++program) {
        const auto &work = ring.work[program];
        auto programPrefix = ringPrefix + "program." + decimal(program) + ".";
        values.emplace_back(programPrefix + "name", work.application);
        values.emplace_back(programPrefix + "submissions", decimal(work.submissions));
        values.emplace_back(programPrefix + "time", decimal(work.microseconds));
      }
    }
  }
  return values;
}

// The processor package's figures: package.temperature and .temperature.limit in degrees Celsius;
// package.limited and .limited.ever, what limits its speed now and has since it was powered on;
// package.throttled, the microseconds its power limits have held it back; package.power.base,
// .sustained, .burst, .peak, .platform.sustained and .platform.burst in milliwatts, each limit with
// its .window in milliseconds; and package.idle.cN, the microseconds in each idle state. Only those
// the processor has.
std::vector<std::pair<std::string, std::string>> packageValues(const Package &of) {
  std::vector<std::pair<std::string, std::string>> values;
  if (!of.available) {
    return values;
  }

  const auto &info = of.info;
  if (info.known & kPackageTemperature) {
    values.emplace_back("package.temperature", std::to_string(info.celsius));
    values.emplace_back("package.temperature.limit", std::to_string(info.limitCelsius));
  }
  if (info.known & kPackageLimitReasons) {
    values.emplace_back("package.limited", limitNames(info.limitedBy));
    values.emplace_back("package.limited.ever", limitNames(info.wasLimitedBy));
  }
  if (info.known & kPackageThrottledTime) {
    values.emplace_back("package.throttled", decimal(info.throttledMicroseconds));
  }

  if (info.baseMilliwatts) {
    values.emplace_back("package.power.base", decimal(info.baseMilliwatts));
  }
  for (const auto &[name, limit] :
       {std::pair{"package.power.sustained", &info.sustained},
        std::pair{"package.power.burst", &info.burst},
        std::pair{"package.power.platform.sustained", &info.platformSustained},
        std::pair{"package.power.platform.burst", &info.platformBurst}}) {
    if (limit->milliwatts) {
      values.emplace_back(name, decimal(limit->milliwatts));
      values.emplace_back(std::string(name) + ".window", decimal(limit->windowMilliseconds));
    }
  }
  if (info.peakMilliwatts) {
    values.emplace_back("package.power.peak", decimal(info.peakMilliwatts));
  }

  for (size_t index = 0; index < info.idleStateCount; ++index) {
    values.emplace_back("package.idle.c" + decimal(info.idleStates[index].state),
                        decimal(info.idleStates[index].microseconds));
  }
  return values;
}

const char *unitName(SensorKind kind) {
  switch (kind) {
  case SensorKind::kTemperature:
    return "millidegrees";
  case SensorKind::kFan:
    return "rpm";
  case SensorKind::kDuration:
    return "seconds";
  case SensorKind::kCount:
    return "count";
  case SensorKind::kState:
    return "state";
  case SensorKind::kPower:
    return "milliwatts";
  }

  return "unknown";
}

// What the processor and the devices measure: sensors.N.name, .driver and .device, then per reading
// sensors.N.reading.M.name, .unit and .value, and .high and .critical where the device has them.
std::vector<std::pair<std::string, std::string>> sensorValues(const std::vector<SensorDevice> &of) {
  std::vector<std::pair<std::string, std::string>> values;
  for (size_t index = 0; index < of.size(); ++index) {
    const auto &device = of[index];
    auto prefix = "sensors." + decimal(index) + ".";
    values.emplace_back(prefix + "name", device.name);
    values.emplace_back(prefix + "driver", device.driver);
    values.emplace_back(prefix + "device", device.device);
    for (size_t at = 0; at < device.readings.size(); ++at) {
      const auto &reading = device.readings[at];
      auto readingPrefix = prefix + "reading." + decimal(at) + ".";
      values.emplace_back(readingPrefix + "name", reading.name);
      values.emplace_back(readingPrefix + "unit", unitName(reading.kind));
      values.emplace_back(readingPrefix + "value", (reading.kind == SensorKind::kState)
                                                       ? reading.text
                                                       : std::to_string(reading.value));
      if (reading.high) {
        values.emplace_back(readingPrefix + "high", std::to_string(*reading.high));
      }
      if (reading.critical) {
        values.emplace_back(readingPrefix + "critical", std::to_string(*reading.critical));
      }
    }
  }
  return values;
}

// Each guest's names, which nest its processes': guest.N.paused, guest.N.process.M.name.
std::vector<std::pair<std::string, std::string>> guestValues(const Snapshot &from) {
  std::vector<std::pair<std::string, std::string>> values;
  for (size_t index = 0; index < from.guests.size(); ++index) {
    const auto &guest = from.guests[index];
    auto prefix = "guest." + decimal(index) + ".";
    values.emplace_back(prefix + "name", guest.name);
    values.emplace_back(prefix + "worker", decimal(guest.worker));
    values.emplace_back(prefix + "paused", guest.paused ? "1" : "0");
    values.emplace_back(prefix + "processors", decimal(guest.processors));
    values.emplace_back(prefix + "memory", decimal(guest.bytes));
    values.emplace_back(prefix + "ballooned", decimal(guest.ballooned));
    values.emplace_back(prefix + "linux.total", decimal(guest.total));
    values.emplace_back(prefix + "linux.free", decimal(guest.free));
    values.emplace_back(prefix + "linux.available", decimal(guest.available));
    values.emplace_back(prefix + "linux.caches", decimal(guest.caches));
    values.emplace_back(prefix + "process.count", decimal(guest.processes.size()));
    for (size_t at = 0; at < guest.processes.size(); ++at) {
      const auto &process = guest.processes[at];
      auto name = prefix + "process." + decimal(at) + ".";
      values.emplace_back(name + "id", decimal(process.id));
      values.emplace_back(name + "parent", decimal(process.parent));
      values.emplace_back(name + "name", process.name);
      values.emplace_back(name + "time", decimal(process.processorMicroseconds));
      values.emplace_back(name + "resident", decimal(process.residentBytes));
    }
  }
  return values;
}

struct NamedProcess {
  const char *name;
  std::string (*read)(const Process &of, uint64_t pageSize);
};

constexpr NamedProcess kProcessNames[] = {
    {"id", [](const Process &of, uint64_t) { return decimal(of.id); }},
    {"parent", [](const Process &of, uint64_t) { return decimal(of.parentId); }},
    {"name", [](const Process &of, uint64_t) { return of.name; }},
    {"state", [](const Process &of, uint64_t) { return std::string(lifecycleName(of.state)); }},
    {"priority", [](const Process &of, uint64_t) { return decimal(of.priority); }},
    {"threads", [](const Process &of, uint64_t) { return decimal(of.threads); }},
    {"time", [](const Process &of, uint64_t) { return decimal(of.processorMicroseconds); }},
    {"created", [](const Process &of, uint64_t) { return decimal(of.createdMicroseconds); }},
    {"resident", [](const Process &of, uint64_t page) { return decimal(of.residentPages * page); }},
    {"private", [](const Process &of, uint64_t page) { return decimal(of.privatePages * page); }},
    {"tables", [](const Process &of, uint64_t page) { return decimal(of.tablePages * page); }},
    {"compressed",
     [](const Process &of, uint64_t page) { return decimal(of.compressedPages * page); }},
    {"lazy", [](const Process &of, uint64_t page) { return decimal(of.lazyPages * page); }},
    {"pagesets", [](const Process &of, uint64_t page) { return decimal(of.pagesetPages * page); }},
    {"pagesets.compressed",
     [](const Process &of, uint64_t page) { return decimal(of.pagesetCompressedPages * page); }},
    {"owned", [](const Process &of, uint64_t page) { return decimal(of.ownedPages * page); }},
    {"kernel", [](const Process &of, uint64_t) { return decimal(of.kernelBytes); }},
};

struct NamedInterface {
  const char *name;
  std::string (*read)(const NetworkInterface &of);
};

constexpr NamedInterface kInterfaceNames[] = {
    {"name", [](const NetworkInterface &of) { return of.name; }},
    {"received.frames", [](const NetworkInterface &of) { return decimal(of.receivedFrames); }},
    {"received.bytes", [](const NetworkInterface &of) { return decimal(of.receivedBytes); }},
    {"received.drops", [](const NetworkInterface &of) { return decimal(of.receiveDrops); }},
    {"sent.frames", [](const NetworkInterface &of) { return decimal(of.sentFrames); }},
    {"sent.bytes", [](const NetworkInterface &of) { return decimal(of.sentBytes); }},
    {"sent.drops", [](const NetworkInterface &of) { return decimal(of.sendDrops); }},
};

// A protocol is named by what it is rather than its position, since the set is fixed by the service
// and a script asking for TCP's errors should not depend on the order: `net.tcp.errors`.
struct NamedProtocol {
  const char *name;
  std::string (*read)(const NetworkProtocol &of);
};

constexpr NamedProtocol kProtocolNames[] = {
    {"sent", [](const NetworkProtocol &of) { return decimal(of.sent); }},
    {"received", [](const NetworkProtocol &of) { return decimal(of.received); }},
    {"forwarded", [](const NetworkProtocol &of) { return decimal(of.forwarded); }},
    {"dropped", [](const NetworkProtocol &of) { return decimal(of.dropped); }},
    {"errors", [](const NetworkProtocol &of) { return decimal(of.errors); }},
};

struct NamedMount {
  const char *name;
  std::string (*read)(const Mount &of);
};

constexpr NamedMount kMountNames[] = {
    {"target", [](const Mount &of) { return of.target; }},
    {"source", [](const Mount &of) { return of.source; }},
    {"format", [](const Mount &of) { return of.format; }},
    {"service", [](const Mount &of) { return of.service; }},
    {"device", [](const Mount &of) { return decimal(of.device); }},
    {"readonly", [](const Mount &of) { return std::string(of.readOnly ? "1" : "0"); }},
    {"label", [](const Mount &of) { return of.label; }},
    {"identifier", [](const Mount &of) { return of.identifier; }},
};

struct NamedDevice {
  const char *name;
  std::string (*read)(const Device &of);
};

constexpr NamedDevice kDeviceNames[] = {
    {"name", [](const Device &of) { return of.name; }},
    {"class", [](const Device &of) { return of.deviceClass; }},
    {"firmware", [](const Device &of) { return of.firmwareName; }},
    {"driver", [](const Device &of) { return of.driver; }},
    {"interrupt",
     [](const Device &of) { return of.hasInterrupt ? decimal(of.interruptNumber) : "-"; }},
    {"registers", [](const Device &of) { return decimal(of.registerAddress); }},

    // The identifiers joined rather than indexed: a device has a few, ordered most specific first,
    // and one name per identifier would give each device a different number of names.
    {"identifiers",
     [](const Device &of) {
       std::string joined;
       for (const auto &identifier : of.identifiers) {
         if (!joined.empty()) {
           joined += ' ';
         }
         joined += identifier;
       }
       return joined;
     }},
};

struct NamedRegion {
  const char *name;
  std::string (*read)(const Region &of, uint64_t pageSize);
};

constexpr NamedRegion kRegionNames[] = {
    {"base", [](const Region &of, uint64_t) { return decimal(of.base); }},
    {"total", [](const Region &of, uint64_t page) { return decimal(of.pages * page); }},
    {"free", [](const Region &of, uint64_t page) { return decimal(of.freePages * page); }},
    {"reserved", [](const Region &of, uint64_t page) { return decimal(of.reservedPages * page); }},

    // The largest order with a free block, the one number indicating whether a large allocation
    // would succeed. Minus one if the region has no free blocks.
    {"largest",
     [](const Region &of, uint64_t) {
       auto largest = std::string("-1");
       for (size_t order = 0; order < of.freeBlocks.size(); ++order) {
         if (of.freeBlocks[order]) {
           largest = decimal(order);
         }
       }
       return largest;
     }},
    {"blocks",
     [](const Region &of, uint64_t) {
       std::string joined;
       for (size_t order = 0; order < of.freeBlocks.size(); ++order) {
         if (!joined.empty()) {
           joined += ' ';
         }
         joined += decimal(of.freeBlocks[order]);
       }
       return joined;
     }},
};
} // namespace

void addLine(std::string &into, const char *format, ...) {
  va_list arguments, again;
  va_start(arguments, format);
  va_copy(again, arguments);
  auto length = static_cast<size_t>(std::max(0, vsnprintf(nullptr, 0, format, again)));
  va_end(again);
  std::string line(length + 1, '\0');
  vsnprintf(line.data(), line.size(), format, arguments);
  va_end(arguments);
  line.back() = '\n';
  into += line;
}

std::string formatBytes(uint64_t bytes) {
  struct Unit {
    uint64_t divisor;
    const char *name;
  };

  static constexpr Unit kUnits[] = {
      {1ull, "B"},         {1ull << 10u, "KB"}, {1ull << 20u, "MB"},
      {1ull << 30u, "GB"}, {1ull << 40u, "TB"},
  };
  constexpr size_t kLargest = (sizeof(kUnits) / sizeof(*kUnits)) - 1;

  size_t unit = 0;
  while ((unit < kLargest) && (bytes >= kUnits[unit + 1].divisor)) {
    ++unit;
  }

  // Rounding can carry into the next unit (a byte short of a megabyte rounds to 1024.0 KB), in
  // which case the unit must change too.
  if ((unit < kLargest) && (scale(bytes, kUnits[unit].divisor).whole >= 1024)) {
    ++unit;
  }

  return unit ? scaled(bytes, kUnits[unit].divisor, kUnits[unit].name) : (decimal(bytes) + " B");
}

std::string formatDuration(uint64_t microseconds) {
  auto seconds = microseconds / kMicrosecondsPerSecond;
  char buffer[64];

  if (seconds < 60) {
    auto hundredths = (microseconds % kMicrosecondsPerSecond) / (kMicrosecondsPerSecond / 100);
    snprintf(buffer, sizeof(buffer), "%llu.%02llus", static_cast<unsigned long long>(seconds),
             static_cast<unsigned long long>(hundredths));
    return buffer;
  }

  auto minutes = (seconds / 60) % 60;
  auto hours = (seconds / 3600) % 24;
  auto days = seconds / 86400;
  seconds %= 60;

  if (days) {
    snprintf(buffer, sizeof(buffer), "%llud %llu:%02llu:%02llu",
             static_cast<unsigned long long>(days), static_cast<unsigned long long>(hours),
             static_cast<unsigned long long>(minutes), static_cast<unsigned long long>(seconds));
  } else if (hours) {
    snprintf(buffer, sizeof(buffer), "%llu:%02llu:%02llu", static_cast<unsigned long long>(hours),
             static_cast<unsigned long long>(minutes), static_cast<unsigned long long>(seconds));
  } else {
    snprintf(buffer, sizeof(buffer), "%llu:%02llu", static_cast<unsigned long long>(minutes),
             static_cast<unsigned long long>(seconds));
  }

  return buffer;
}

namespace {
// A percentage to one decimal, without the sign.
std::string percentage(uint64_t part, uint64_t whole) {
  if (!whole) {
    return "0.0";
  }

  auto tenths = (part * 1000 + (whole / 2)) / whole;
  char buffer[32];
  snprintf(buffer, sizeof(buffer), "%llu.%llu", static_cast<unsigned long long>(tenths / 10),
           static_cast<unsigned long long>(tenths % 10));
  return buffer;
}

std::string percent(uint64_t part, uint64_t whole) { return percentage(part, whole) + "%"; }

// "[dd-]hh:mm:ss", leaving out the hours when there are none and `hours` is false.
std::string clockTime(uint64_t microseconds, bool hours) {
  auto seconds = microseconds / kMicrosecondsPerSecond;
  auto days = seconds / 86400;
  hours = hours || days || (seconds >= 3600);

  char buffer[64];
  if (days) {
    snprintf(buffer, sizeof(buffer), "%llu-", static_cast<unsigned long long>(days));
  } else {
    buffer[0] = 0;
  }

  auto used = strlen(buffer);
  if (hours) {
    snprintf(buffer + used, sizeof(buffer) - used,
             "%02llu:", static_cast<unsigned long long>((seconds / 3600) % 24));
    used = strlen(buffer);
  }
  snprintf(buffer + used, sizeof(buffer) - used, "%02llu:%02llu",
           static_cast<unsigned long long>((seconds / 60) % 60),
           static_cast<unsigned long long>(seconds % 60));
  return buffer;
}
} // namespace

std::string formatPercent(uint64_t part, uint64_t whole) {
  return percent(std::min(part, whole), whole);
}

std::string formatShare(uint64_t before, uint64_t after, uint64_t elapsedMicroseconds) {
  if ((after <= before) || !elapsedMicroseconds) {
    return "0.0%";
  }

  return percent(after - before, elapsedMicroseconds);
}

std::string formatPosixTime(uint64_t microseconds) { return clockTime(microseconds, true); }

std::string formatPosixElapsed(uint64_t microseconds) { return clockTime(microseconds, false); }

std::string formatPosixShare(uint64_t part, uint64_t whole) { return percentage(part, whole); }

std::optional<uint32_t> busyMegahertz(const Processor &before, const Processor &after) {
  if (!after.referenceMegahertz || (after.referenceCycles <= before.referenceCycles) ||
      (after.activeCycles < before.activeCycles)) {
    return std::nullopt;
  }
  auto active = static_cast<double>(after.activeCycles - before.activeCycles);
  auto reference = static_cast<double>(after.referenceCycles - before.referenceCycles);
  return static_cast<uint32_t>(after.referenceMegahertz * active / reference + 0.5);
}

MemorySummary summarise(const Memory &memory) {
  MemorySummary summary;
  summary.totalBytes = memory.totalPages * memory.pageSize;
  summary.freeBytes = memory.freePages * memory.pageSize;
  summary.cachedBytes = memory.cachedPages * memory.pageSize;
  summary.dirtyBytes = memory.dirtyPages * memory.pageSize;
  summary.lazyBytes = memory.lazyPages * memory.pageSize;
  summary.kernelBytes = memory.kernelPages * memory.pageSize;
  summary.heapBytes = memory.kernelHeapPages * memory.pageSize;
  summary.heapInUseBytes = memory.kernelHeapBytesInUse;
  summary.stackBytes = memory.kernelStackPages * memory.pageSize;
  summary.tableBytes = memory.kernelTablePages * memory.pageSize;
  summary.deviceBytes = memory.kernelDevicePages * memory.pageSize;
  summary.reservedBytes = memory.reservedPages * memory.pageSize;
  summary.compressedBytes = memory.compressedPages * memory.pageSize;
  summary.storeBytes = memory.storePages * memory.pageSize;

  // Memory neither free nor reclaimable. Clamped rather than allowed to wrap: the counters are read
  // together, but cache can be released between the kernel building the answer and this summing it,
  // and a used figure of eighteen exabytes is worse than zero.
  auto spare = summary.freeBytes + summary.cachedBytes + summary.lazyBytes;
  summary.usedBytes = (summary.totalBytes > spare) ? (summary.totalBytes - spare) : 0;
  return summary;
}

const char *pressureName(Pressure pressure) {
  switch (pressure) {
  case Pressure::kNormal:
    return "normal";
  case Pressure::kWarning:
    return "warning";
  case Pressure::kCritical:
    return "critical";
  }

  return "unknown";
}

const char *lifecycleName(Lifecycle state) {
  switch (state) {
  case Lifecycle::kRunning:
    return "running";
  case Lifecycle::kExiting:
    return "exiting";
  case Lifecycle::kExited:
    return "exited";
  }

  return "unknown";
}

Wanted wantedFor(const char *name) {
  // Every field set explicitly. An omitted field takes its default, and every default is true, so
  // "read only memory" would read everything.
  Wanted wanted = {.memory = false,
                   .processors = false,
                   .performanceLevels = false,
                   .processes = false,
                   .mounts = false,
                   .devices = false,
                   .allocator = false,
                   .network = false,
                   .energy = false,
                   .package = false,
                   .gpus = false,
                   .sensors = false,
                   .guests = false};
  if (!name || !*name) {
    return {.memory = true,
            .processors = true,
            .performanceLevels = true,
            .processes = true,
            .mounts = true,
            .devices = true,
            .allocator = true,
            .network = true,
            .energy = true,
            .package = true,
            .gpus = true,
            .sensors = true,
            .guests = true};
  }

  auto group = firstComponent(name);
  if (group == "memory") {
    wanted.memory = true;
  } else if (group == "process") {
    // Memory as well, for its page size: a process's figures are in pages, and without it every one
    // would print as zero bytes.
    wanted.processes = true;
    wanted.memory = true;
  } else if (group == "mount") {
    wanted.mounts = true;
  } else if (group == "device") {
    wanted.devices = true;
  } else if (group == "allocator") {
    wanted.allocator = true;
  } else if (group == "net") {
    wanted.network = true;
  } else if (group == "energy") {
    wanted.energy = true;
  } else if (group == "package") {
    wanted.package = true;
  } else if (group == "gpu") {
    wanted.gpus = true;
  } else if (group == "sensors") {
    wanted.sensors = true;
  } else if (group == "guest") {
    wanted.guests = true;
  } else if ((group == "cpu") || (group == "machine")) {
    // One branch for both, since the uptime comes with the processor statistics.
    wanted.processors = true;
    wanted.performanceLevels = group == "cpu";
  }

  return wanted;
}

bool namedValue(const Snapshot &from, const char *name, std::string &into) {
  if (!name) {
    return false;
  }

  for (const auto &named : kNames) {
    if (strcmp(named.name, name) == 0) {
      into = named.read(from);
      return true;
    }
  }

  size_t index = 0;
  std::string rest;

  if (indexedName(name, "cpu", index, rest)) {
    if (index >= from.processors.size()) {
      return false;
    }

    for (const auto &named : kProcessorNames) {
      if (rest == named.name) {
        into = named.read(from.processors[index], from.upMicroseconds);
        return true;
      }
    }

    for (const auto &[name, value] : powerStateValues(from.processors[index])) {
      if (rest == name) {
        into = value;
        return true;
      }
    }

    return false;
  }

  if (indexedName(name, "process", index, rest)) {
    if (index >= from.processes.size()) {
      return false;
    }

    for (const auto &named : kProcessNames) {
      if (rest == named.name) {
        into = named.read(from.processes[index], from.memory.pageSize);
        return true;
      }
    }

    return false;
  }

  if (indexedName(name, "mount", index, rest)) {
    if (index >= from.mounts.size()) {
      return false;
    }

    for (const auto &named : kMountNames) {
      if (rest == named.name) {
        into = named.read(from.mounts[index]);
        return true;
      }
    }

    return false;
  }

  if (indexedName(name, "device", index, rest)) {
    if (index >= from.devices.size()) {
      return false;
    }

    for (const auto &named : kDeviceNames) {
      if (rest == named.name) {
        into = named.read(from.devices[index]);
        return true;
      }
    }

    return false;
  }

  if (strncmp(name, "guest.", 6) == 0) {
    for (auto &[key, value] : guestValues(from)) {
      if (key == name) {
        into = std::move(value);
        return true;
      }
    }
    return false;
  }

  if (indexedName(name, "net.interface", index, rest)) {
    if (index >= from.network.interfaces.size()) {
      return false;
    }

    for (const auto &named : kInterfaceNames) {
      if (rest == named.name) {
        into = named.read(from.network.interfaces[index]);
        return true;
      }
    }

    return false;
  }

  for (const auto &protocol : from.network.protocols) {
    for (const auto &named : kProtocolNames) {
      if (name == "net." + protocol.name + "." + named.name) {
        into = named.read(protocol);
        return true;
      }
    }
  }

  for (const auto &values : {energyValues(from.energy), packageValues(from.package),
                             gpuValues(from.gpus), sensorValues(from.sensors)}) {
    for (const auto &[known, value] : values) {
      if (name == known) {
        into = value;
        return true;
      }
    }
  }

  if (indexedName(name, "allocator.region", index, rest)) {
    if (index >= from.allocator.regions.size()) {
      return false;
    }

    for (const auto &named : kRegionNames) {
      if (rest == named.name) {
        into = named.read(from.allocator.regions[index], from.allocator.pageSize);
        return true;
      }
    }
  }

  return false;
}

void eachNamedValue(const Snapshot &from, const char *prefix,
                    const std::function<void(const std::string &, const std::string &)> &to) {
  for (const auto &named : kNames) {
    if (underPrefix(named.name, prefix)) {
      to(named.name, named.read(from));
    }
  }

  for (size_t index = 0; index < from.processors.size(); ++index) {
    for (const auto &named : kProcessorNames) {
      auto name = "cpu." + decimal(index) + "." + named.name;
      if (underPrefix(name, prefix)) {
        to(name, named.read(from.processors[index], from.upMicroseconds));
      }
    }

    for (const auto &[state, value] : powerStateValues(from.processors[index])) {
      auto name = "cpu." + decimal(index) + "." + state;
      if (underPrefix(name, prefix)) {
        to(name, value);
      }
    }
  }

  for (size_t index = 0; index < from.processes.size(); ++index) {
    for (const auto &named : kProcessNames) {
      auto name = "process." + decimal(index) + "." + named.name;
      if (underPrefix(name, prefix)) {
        to(name, named.read(from.processes[index], from.memory.pageSize));
      }
    }
  }

  for (size_t index = 0; index < from.mounts.size(); ++index) {
    for (const auto &named : kMountNames) {
      auto name = "mount." + decimal(index) + "." + named.name;
      if (underPrefix(name, prefix)) {
        to(name, named.read(from.mounts[index]));
      }
    }
  }

  for (size_t index = 0; index < from.devices.size(); ++index) {
    for (const auto &named : kDeviceNames) {
      auto name = "device." + decimal(index) + "." + named.name;
      if (underPrefix(name, prefix)) {
        to(name, named.read(from.devices[index]));
      }
    }
  }

  for (size_t index = 0; index < from.allocator.regions.size(); ++index) {
    for (const auto &named : kRegionNames) {
      auto name = "allocator.region." + decimal(index) + "." + named.name;
      if (underPrefix(name, prefix)) {
        to(name, named.read(from.allocator.regions[index], from.allocator.pageSize));
      }
    }
  }

  for (const auto &[name, value] : guestValues(from)) {
    if (underPrefix(name, prefix)) {
      to(name, value);
    }
  }

  for (size_t index = 0; index < from.network.interfaces.size(); ++index) {
    for (const auto &named : kInterfaceNames) {
      auto name = "net.interface." + decimal(index) + "." + named.name;
      if (underPrefix(name, prefix)) {
        to(name, named.read(from.network.interfaces[index]));
      }
    }
  }

  for (const auto &protocol : from.network.protocols) {
    for (const auto &named : kProtocolNames) {
      auto name = "net." + protocol.name + "." + named.name;
      if (underPrefix(name, prefix)) {
        to(name, named.read(protocol));
      }
    }
  }

  for (const auto &values : {energyValues(from.energy), packageValues(from.package),
                             gpuValues(from.gpus), sensorValues(from.sensors)}) {
    for (const auto &[name, value] : values) {
      if (underPrefix(name, prefix)) {
        to(name, value);
      }
    }
  }
}
} // namespace desktop::stats::text

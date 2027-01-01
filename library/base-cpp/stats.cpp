/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Statistics client
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/stats.h>
#include <base/system/system.h>
#include <memory>
#include <mutex>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stats.capnp.h>
#include <stats.rpc.h>

// The client half of services/stats/stats.capnp.
//
// Part of libbase-cpp rather than a separate library, since its callers want it synchronously from
// ordinary code, and a separate shared object would add a soname and a NEEDED entry to every small
// utility for a few hundred lines. The C library will also need it for statfs, sysinfo and
// sysconf(_SC_NPROCESSORS_ONLN).
namespace desktop::stats {
namespace {

Pressure pressureOf(::PressureLevel level) {
  switch (level) {
  case ::PressureLevel::NORMAL:
    return Pressure::kNormal;
  case ::PressureLevel::WARNING:
    return Pressure::kWarning;
  case ::PressureLevel::CRITICAL:
    return Pressure::kCritical;
  }

  return Pressure::kNormal;
}

Lifecycle lifecycleOf(::ProcessInfo::Lifecycle state) {
  switch (state) {
  case ::ProcessInfo::Lifecycle::RUNNING:
    return Lifecycle::kRunning;
  case ::ProcessInfo::Lifecycle::EXITING:
    return Lifecycle::kExiting;
  case ::ProcessInfo::Lifecycle::EXITED:
    return Lifecycle::kExited;
  }

  return Lifecycle::kExited;
}

base::Task reachService(base::Executor &executor, base::Channel &found) {
  auto opened = co_await base::openService(executor, "stats");
  if (opened.ok()) {
    found = opened.handles.service.take();
  } else {
    base::logError("Could not reach the statistics service: %ld.",
                   static_cast<long>(opened.status()));
  }

  executor.stop();
}

base::Task readMemoryFrom(base::Executor &executor, rpc::Stats::Client &stats, Memory &into,
                          bool &ok) {
  auto answer = co_await stats.memoryRequest().send();
  if (!answer.ok()) {
    base::logError("Reading memory statistics failed with %ld.",
                   static_cast<long>(answer.status()));
    executor.stop();
    co_return;
  }

  auto memory = answer.results().getMemory();
  into.totalPages = memory.getTotalPages();
  into.freePages = memory.getFreePages();
  into.cachedPages = memory.getCachedPages();
  into.dirtyPages = memory.getDirtyPages();
  into.kernelPages = memory.getKernelPages();
  into.pageSize = memory.getPageSize();
  into.faultReclaims = memory.getFaultReclaims();
  into.compressedPages = memory.getCompressedPages();
  into.storePages = memory.getStorePages();
  into.decompressions = memory.getDecompressions();
  into.compressions = memory.getCompressions();
  into.quickDecompressions = memory.getQuickDecompressions();
  into.incompressiblePages = memory.getIncompressiblePages();
  into.drops = memory.getDrops();
  into.quickRefetches = memory.getQuickRefetches();
  into.unattributedPages = memory.getUnattributedPages();
  into.kernelHeapPages = memory.getKernelHeapPages();
  into.kernelHeapBytesInUse = memory.getKernelHeapBytesInUse();
  into.kernelStackPages = memory.getKernelStackPages();
  into.kernelTablePages = memory.getKernelTablePages();
  into.kernelDevicePages = memory.getKernelDevicePages();
  into.reservedPages = memory.getReservedPages();
  into.lazyPages = memory.getLazyPages();
  into.pressure = pressureOf(memory.getPressure());

  ok = true;
  executor.stop();
}

base::Task readProcessorsFrom(base::Executor &executor, rpc::Stats::Client &stats,
                              std::vector<Processor> &into, uint64_t &upMicroseconds, bool &ok) {
  auto answer = co_await stats.processorsRequest().send();
  if (!answer.ok()) {
    base::logError("Reading processor statistics failed with %ld.",
                   static_cast<long>(answer.status()));
    executor.stop();
    co_return;
  }

  upMicroseconds = answer.results().getUpMicroseconds();
  for (auto entry : answer.results().getProcessors()) {
    auto &processor = into.emplace_back(Processor{
        .number = entry.getNumber(),
        .idleMicroseconds = entry.getIdleMicroseconds(),
        .runningProcessId = entry.getRunningProcessId(),
        .idle = entry.getIdle(),
        .ipiCalls = entry.getIpiCalls(),
    });
    for (auto entered : entry.getIdleStateEntries()) {
      processor.idleStateEntries.push_back(entered);
    }
    for (auto spent : entry.getIdleStateMicroseconds()) {
      processor.idleStateMicroseconds.push_back(spent);
    }
    processor.performanceState = entry.getPerformanceState();
    processor.hardwareRequest = entry.getHardwareRequest();
    processor.referenceMegahertz = entry.getReferenceMegahertz();
    processor.activeCycles = entry.getActiveCycles();
    processor.referenceCycles = entry.getReferenceCycles();
    processor.coreKind = static_cast<SystemCoreKind>(entry.getCoreKind());
    processor.capacity = entry.getCapacity();
    for (auto spent : entry.getPerformanceStateMicroseconds()) {
      processor.performanceStateMicroseconds.push_back(spent);
    }
  }

  ok = true;
  executor.stop();
}

base::Task readPerformanceLevelsFrom(base::Executor &executor, rpc::Stats::Client &stats,
                                     std::vector<Processor> &into, bool &ok) {
  auto answer = co_await stats.performanceLevelsRequest().send();
  if (!answer.ok()) {
    // kNoCall is every processor that does not choose its own frequency.
    if (answer.status() == SystemCallError::kNoCall) {
      ok = true;
    } else {
      base::logError("Reading the processors' performance levels failed with %ld.",
                     static_cast<long>(answer.status()));
    }
    executor.stop();
    co_return;
  }

  for (auto entry : answer.results().getProcessors()) {
    for (auto &processor : into) {
      if (processor.number == entry.getProcessor()) {
        processor.levels = {.processor = entry.getProcessor(),
                            .highest = entry.getHighest(),
                            .guaranteed = entry.getGuaranteed(),
                            .highestChanged = entry.getHighestChanged(),
                            .guaranteedChanged = entry.getGuaranteedChanged()};
      }
    }
  }

  ok = true;
  executor.stop();
}

base::Task readProcessesFrom(base::Executor &executor, rpc::Stats::Client &stats,
                             std::vector<Process> &into, bool &ok) {
  uint64_t cursor = 0;

  for (;;) {
    auto request = stats.processesRequest();
    request.setCursor(cursor);

    auto answer = co_await request.send();
    if (!answer.ok()) {
      base::logError("Reading the process list failed with %ld.",
                     static_cast<long>(answer.status()));
      executor.stop();
      co_return;
    }

    for (auto entry : answer.results().getProcesses()) {
      into.push_back({
          .id = entry.getId(),
          .parentId = entry.getParentId(),
          .name = entry.getName().cStr(),
          .state = lifecycleOf(entry.getState()),
          .priority = entry.getPriority(),
          .system = entry.getSystem(),
          .threads = entry.getThreads(),
          .processorMicroseconds = entry.getProcessorMicroseconds(),
          .createdMicroseconds = entry.getCreatedMicroseconds(),
          .residentPages = entry.getResidentPages(),
          .privatePages = entry.getPrivatePages(),
          .tablePages = entry.getTablePages(),
          .compressedPages = entry.getCompressedPages(),
          .pagesetPages = entry.getPagesetPages(),
          .pagesetCompressedPages = entry.getPagesetCompressedPages(),
          .ownedPages = entry.getOwnedPages(),
          .kernelBytes = entry.getKernelBytes(),
          .lazyPages = entry.getLazyPages(),
      });
    }

    if (!answer.results().getMore()) {
      break;
    }

    cursor = answer.results().getNext();
  }

  ok = true;
  executor.stop();
}

base::Task readMountsFrom(base::Executor &executor, rpc::Stats::Client &stats,
                          std::vector<Mount> &into, bool &ok) {
  auto answer = co_await stats.mountsRequest().send();
  if (!answer.ok()) {
    base::logError("Reading the mount table failed with %ld.", static_cast<long>(answer.status()));
    executor.stop();
    co_return;
  }

  for (auto entry : answer.results().getMounts()) {
    into.push_back({
        .target = entry.getTarget().cStr(),
        .source = entry.getSource().cStr(),
        .format = entry.getFormat().cStr(),
        .service = entry.getService().cStr(),
        .device = entry.getDevice(),
        .readOnly = entry.getReadOnly(),
        .label = entry.getLabel().cStr(),
        .identifier = entry.getIdentifier().cStr(),
    });
  }

  ok = true;
  executor.stop();
}

base::Task readGuestsFrom(base::Executor &executor, rpc::Stats::Client &stats,
                          std::vector<Guest> &into, bool &ok) {
  auto answer = co_await stats.guestsRequest().send();
  if (!answer.ok()) {
    base::logError("Reading the guests failed with %ld.", static_cast<long>(answer.status()));
    executor.stop();
    co_return;
  }

  for (auto entry : answer.results().getGuests()) {
    Guest guest{
        .worker = entry.getProcess(),
        .name = entry.getName().cStr(),
        .paused = entry.getPaused(),
        .processors = entry.getProcessors(),
        .bytes = entry.getBytes(),
        .ballooned = entry.getBallooned(),
        .total = entry.getTotal(),
        .free = entry.getFree(),
        .available = entry.getAvailable(),
        .caches = entry.getCaches(),
    };
    for (auto process : entry.getProcesses()) {
      guest.processes.push_back({
          .id = process.getId(),
          .parent = process.getParent(),
          .name = process.getName().cStr(),
          .processorMicroseconds = process.getProcessorMicroseconds(),
          .residentBytes = process.getResident(),
      });
    }
    into.push_back(std::move(guest));
  }

  ok = true;
  executor.stop();
}

base::Task readNetworkFrom(base::Executor &executor, rpc::Stats::Client &stats, Network &into,
                           bool &ok) {
  auto answer = co_await stats.networkRequest().send();
  if (!answer.ok()) {
    base::logError("Reading the network counters failed with %ld.",
                   static_cast<long>(answer.status()));
    executor.stop();
    co_return;
  }

  for (auto entry : answer.results().getInterfaces()) {
    into.interfaces.push_back({
        .name = entry.getName().cStr(),
        .receivedFrames = entry.getReceivedFrames(),
        .receivedBytes = entry.getReceivedBytes(),
        .receiveDrops = entry.getReceiveDrops(),
        .sentFrames = entry.getSentFrames(),
        .sentBytes = entry.getSentBytes(),
        .sendDrops = entry.getSendDrops(),
    });
  }

  for (auto entry : answer.results().getProtocols()) {
    into.protocols.push_back({
        .name = entry.getName().cStr(),
        .sent = entry.getSent(),
        .received = entry.getReceived(),
        .forwarded = entry.getForwarded(),
        .dropped = entry.getDropped(),
        .errors = entry.getErrors(),
    });
  }

  ok = true;
  executor.stop();
}

base::Task readGpusFrom(base::Executor &executor, rpc::Stats::Client &stats, std::vector<Gpu> &into,
                        bool &ok) {
  auto answer = co_await stats.gpusRequest().send();
  if (!answer.ok()) {
    base::logError("Reading the GPUs failed with %ld.", static_cast<long>(answer.status()));
    executor.stop();
    co_return;
  }

  for (auto entry : answer.results().getGpus()) {
    Gpu gpu{
        .name = entry.getName().cStr(),
        .driver = entry.getDriver().cStr(),
        .device = entry.getDevice().cStr(),
        .reports = entry.getReports(),
        .graphicsClock = entry.getGraphicsClock(),
        .fabricClock = entry.getFabricClock(),
        .busy = entry.getBusy(),
        .graphicsOn = entry.getGraphicsOn(),
        .rings = {},
        .upMicroseconds = entry.getUpMicroseconds(),
    };
    for (auto ring : entry.getRings()) {
      GpuRing listed{.name = ring.getName().cStr(),
                     .pending = ring.getPending(),
                     .idleMicroseconds = ring.getIdleMicroseconds(),
                     .work = {}};
      for (auto work : ring.getWork()) {
        listed.work.push_back({.application = work.getApplication().cStr(),
                               .submissions = work.getSubmissions(),
                               .microseconds = work.getMicroseconds()});
      }
      gpu.rings.push_back(std::move(listed));
    }
    into.push_back(std::move(gpu));
  }

  ok = true;
  executor.stop();
}

base::Task readEnergyFrom(base::Executor &executor, rpc::Stats::Client &stats, Energy &into,
                          bool &ok) {
  auto answer = co_await stats.energyRequest().send();
  if (!answer.ok()) {
    // A processor without energy counters is not a failure; the caller sees `available` false.
    if (answer.status() == SystemCallError::kNoCall) {
      into.available = false;
      ok = true;
    } else {
      base::logError("Reading the energy counters failed with %ld.",
                     static_cast<long>(answer.status()));
    }
    executor.stop();
    co_return;
  }

  into.available = true;
  auto domains = answer.results().getDomains();
  auto counted = [domains](uint32_t bit, uint64_t microjoules) -> std::optional<uint64_t> {
    return (domains & bit) ? std::optional<uint64_t>(microjoules) : std::nullopt;
  };
  into.packageMicrojoules = answer.results().getPackageMicrojoules();
  into.coresMicrojoules = counted(kEnergyCores, answer.results().getCoresMicrojoules());
  into.graphicsMicrojoules = counted(kEnergyGraphics, answer.results().getGraphicsMicrojoules());
  into.memoryMicrojoules = counted(kEnergyMemory, answer.results().getMemoryMicrojoules());
  into.platformMicrojoules = counted(kEnergyPlatform, answer.results().getPlatformMicrojoules());
  into.upMicroseconds = answer.results().getUpMicroseconds();
  into.cores.clear();
  for (auto entry : answer.results().getCores()) {
    into.cores.push_back(
        {.processor = entry.getProcessor(), .microjoules = entry.getMicrojoules()});
  }

  ok = true;
  executor.stop();
}

base::Task readPackageFrom(base::Executor &executor, rpc::Stats::Client &stats, Package &into,
                           bool &ok) {
  auto answer = co_await stats.packageRequest().send();
  into = {};
  if (!answer.ok()) {
    // As for the energy counters.
    if (answer.status() == SystemCallError::kNoCall) {
      ok = true;
    } else {
      base::logError("Reading the processor package failed with %ld.",
                     static_cast<long>(answer.status()));
    }
    executor.stop();
    co_return;
  }

  auto from = answer.results().getPackage();
  auto limit = [](::PackageInfo::PowerLimit::Reader from) {
    return SystemPowerLimit{.milliwatts = from.getMilliwatts(),
                            .windowMilliseconds = from.getWindowMilliseconds()};
  };
  into.available = true;
  into.upMicroseconds = answer.results().getUpMicroseconds();
  into.info.known = from.getKnown();
  into.info.celsius = from.getCelsius();
  into.info.limitCelsius = from.getLimitCelsius();
  into.info.limitedBy = from.getLimitedBy();
  into.info.wasLimitedBy = from.getWasLimitedBy();
  into.info.throttledMicroseconds = from.getThrottledMicroseconds();
  into.info.baseMilliwatts = from.getBaseMilliwatts();
  into.info.sustained = limit(from.getSustained());
  into.info.burst = limit(from.getBurst());
  into.info.platformSustained = limit(from.getPlatformSustained());
  into.info.platformBurst = limit(from.getPlatformBurst());
  into.info.peakMilliwatts = from.getPeakMilliwatts();
  for (auto state : from.getIdleStates()) {
    if (into.info.idleStateCount < kMaxPackageIdleStates) {
      into.info.idleStates[into.info.idleStateCount++] = {.state = state.getState(),
                                                          .microseconds = state.getMicroseconds()};
    }
  }

  ok = true;
  executor.stop();
}

SensorKind sensorKindOf(::SensorKind kind) {
  switch (kind) {
  case ::SensorKind::TEMPERATURE:
    return SensorKind::kTemperature;
  case ::SensorKind::FAN:
    return SensorKind::kFan;
  case ::SensorKind::DURATION:
    return SensorKind::kDuration;
  case ::SensorKind::COUNT:
    return SensorKind::kCount;
  case ::SensorKind::STATE:
    return SensorKind::kState;
  case ::SensorKind::POWER:
    return SensorKind::kPower;
  }

  return SensorKind::kCount;
}

base::Task readSensorsFrom(base::Executor &executor, rpc::Stats::Client &stats,
                           std::vector<SensorDevice> &into, bool &ok) {
  auto answer = co_await stats.sensorsRequest().send();
  into.clear();
  if (!answer.ok()) {
    base::logError("Reading the sensors failed with %ld.", static_cast<long>(answer.status()));
    executor.stop();
    co_return;
  }

  for (auto entry : answer.results().getDevices()) {
    SensorDevice device{.name = entry.getName().cStr(),
                        .driver = entry.getDriver().cStr(),
                        .device = entry.getDevice().cStr(),
                        .readings = {}};
    for (auto reading : entry.getReadings()) {
      device.readings.push_back(
          {.name = reading.getName().cStr(),
           .kind = sensorKindOf(reading.getKind()),
           .value = reading.getValue(),
           .text = reading.getText().cStr(),
           .high = reading.getHasHigh() ? std::optional(reading.getHigh()) : std::nullopt,
           .critical =
               reading.getHasCritical() ? std::optional(reading.getCritical()) : std::nullopt});
    }
    into.push_back(std::move(device));
  }

  ok = true;
  executor.stop();
}

base::Task readDevicesFrom(base::Executor &executor, rpc::Stats::Client &stats,
                           std::vector<Device> &into, std::string deviceClass, bool &ok) {
  auto request = stats.devicesRequest();
  request.setClass(deviceClass.c_str());

  auto answer = co_await request.send();
  if (!answer.ok()) {
    base::logError("Reading the device list failed with %ld.", static_cast<long>(answer.status()));
    executor.stop();
    co_return;
  }

  for (auto entry : answer.results().getDevices()) {
    Device device{
        .name = entry.getName().cStr(),
        .deviceClass = entry.getClass().cStr(),
        .firmwareName = entry.getFirmwareName().cStr(),
        .identifiers = {},
        .driver = entry.getDriver().cStr(),
        .registerAddress = entry.getRegisterAddress(),
        .registerSize = entry.getRegisterSize(),
        .interruptNumber = entry.getInterruptNumber(),
        .hasInterrupt = entry.getHasInterrupt(),
    };

    for (auto identifier : entry.getIdentifiers()) {
      device.identifiers.push_back(identifier.cStr());
    }

    into.push_back(std::move(device));
  }

  ok = true;
  executor.stop();
}

base::Task readAllocatorFrom(base::Executor &executor, rpc::Stats::Client &stats, Allocator &into,
                             bool &ok) {
  auto answer = co_await stats.allocatorRequest().send();
  if (!answer.ok()) {
    base::logError("Reading the allocator failed with %ld.", static_cast<long>(answer.status()));
    executor.stop();
    co_return;
  }

  auto described = answer.results().getAllocator();
  into.pageSize = described.getPageSize();
  into.magazinePages = described.getMagazinePages();

  for (auto region : described.getRegions()) {
    Region held{
        .base = region.getBase(),
        .pages = region.getPages(),
        .freePages = region.getFreePages(),
        .reservedPages = region.getReservedPages(),
        .freeBlocks = {},
    };

    for (auto blocks : region.getFreeBlocks()) {
      held.freeBlocks.push_back(blocks);
    }

    into.regions.push_back(std::move(held));
  }

  auto pool = described.getPool();
  into.pool.pages = pool.getPages();
  into.pool.freePages = pool.getFreePages();
  for (auto blocks : pool.getFreeBlocks()) {
    into.pool.freeBlocks.push_back(blocks);
  }

  ok = true;
  executor.stop();
}

ThreadState threadStateOf(::ThreadState state) {
  switch (state) {
  case ::ThreadState::STARTING:
    return ThreadState::kStarting;
  case ::ThreadState::READY:
    return ThreadState::kReady;
  case ::ThreadState::RUNNING:
    return ThreadState::kRunning;
  case ::ThreadState::WAITING:
    return ThreadState::kWaiting;
  case ::ThreadState::ENDING:
    return ThreadState::kEnding;
  }

  return ThreadState::kWaiting;
}

base::Task readThreadsFrom(base::Executor &executor, rpc::Stats::Client &stats, uint64_t process,
                           std::vector<Thread> &into, bool &ok) {
  uint64_t cursor = 0;

  for (;;) {
    auto request = stats.threadsRequest();
    request.setProcess(process);
    request.setCursor(cursor);

    auto answer = co_await request.send();
    if (!answer.ok()) {
      // A process that exited after it was listed is normal, so it is not logged; the caller gets
      // false and decides.
      if (answer.status() != SystemCallError::kNotFound) {
        base::logError("Reading the thread list failed with %ld.",
                       static_cast<long>(answer.status()));
      }

      executor.stop();
      co_return;
    }

    for (auto entry : answer.results().getThreads()) {
      into.push_back({
          .id = entry.getId(),
          .processorMicroseconds = entry.getProcessorMicroseconds(),
          .state = threadStateOf(entry.getState()),
          .priority = entry.getPriority(),
          .absolutePriority = entry.getAbsolutePriority(),
          .servicingPager = entry.getServicingPager(),
          .name = entry.getName().cStr(),
      });
    }

    if (!answer.results().getMore()) {
      break;
    }

    cursor = answer.results().getNext();
  }

  ok = true;
  executor.stop();
}

base::Task readSpaceFrom(base::Executor &executor, rpc::Stats::Client &stats, std::string target,
                         Space &into, bool &ok) {
  auto request = stats.spaceRequest();
  request.setTarget(target.c_str());

  auto answer = co_await request.send();
  if (!answer.ok()) {
    // A format that cannot report free space is not a failure, so it is not logged; the caller gets
    // false and decides what to print.
    if ((answer.status() != SystemCallError::kNoCall) &&
        (answer.status() != SystemCallError::kNotFound)) {
      base::logError("Reading free space failed with %ld.", static_cast<long>(answer.status()));
    }

    executor.stop();
    co_return;
  }

  auto space = answer.results().getSpace();
  into.blockSize = space.getBlockSize();
  into.totalBlocks = space.getTotalBlocks();
  into.freeBlocks = space.getFreeBlocks();
  into.files = space.getFiles();
  into.discardedBlocks = space.getDiscardedBlocks();

  ok = true;
  executor.stop();
}

// The channel, opened when first needed and kept while the service runs.
//
// Opened by an explicit call rather than a static constructor, which would connect to the
// statistics service in every program linking this library (all of them). See library/README.md on
// the cost of static constructors in shared objects.
//
// One executor and client serve the whole process, and each read runs them on its caller's thread,
// so `mutex` keeps reads to one thread at a time: an executor is single-threaded, and two threads
// running it at once corrupt its queue and the client's calls, as two of Chromium's threads calling
// statvfs together did.
class Connection {
public:
  std::mutex &mutex() { return mutex_; }

  rpc::Stats::Client *client() {
    if (reached_ && !(transport_ && base::connectionLost(*transport_))) {
      return stats_.get();
    }

    // Opened again once the statistics service has ended, which starts it again (see
    // library/loader.md#when-a-service-ends), but not after an open failed. The old client's
    // reader ends when the executor next runs, which the open below does.
    stats_.reset();
    transport_.reset();
    reached_ = true;

    if (!base::bootstrapChannel().isValid() || !executor_.valid()) {
      base::logError("No service registry; cannot reach the statistics service.");
      return nullptr;
    }

    base::Channel found;
    executor_.spawn(reachService(executor_, found));
    executor_.run();
    if (!found.valid()) {
      return nullptr;
    }

    transport_ =
        std::make_unique<base::rpc::Client>(executor_, std::move(found), rpc::Stats::kInterfaceId);
    transport_->start();
    stats_ = std::make_unique<rpc::Stats::Client>(*transport_);
    return stats_.get();
  }

  base::Executor &executor() { return executor_; }

private:
  std::mutex mutex_;
  base::Executor executor_;
  bool reached_ = false;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Stats::Client> stats_;
};

Connection &connection() {
  static Connection instance;
  return instance;
}

// Runs the read `start` makes on the shared connection, from any thread, one at a time. False if
// the service cannot be reached or the read failed.
template <typename Start> bool withStats(Start start) {
  auto &shared = connection();
  std::lock_guard lock(shared.mutex());
  auto *stats = shared.client();
  if (!stats) {
    return false;
  }

  auto ok = false;
  auto &executor = shared.executor();
  executor.spawn(start(executor, *stats, ok));
  executor.run();
  return ok;
}
} // namespace

bool readMemory(Memory &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readMemoryFrom(executor, stats, into, ok);
  });
}

bool readProcessors(std::vector<Processor> &into, uint64_t &upMicroseconds) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readProcessorsFrom(executor, stats, into, upMicroseconds, ok);
  });
}

bool readPerformanceLevels(std::vector<Processor> &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readPerformanceLevelsFrom(executor, stats, into, ok);
  });
}

bool readProcesses(std::vector<Process> &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readProcessesFrom(executor, stats, into, ok);
  });
}

bool readMounts(std::vector<Mount> &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readMountsFrom(executor, stats, into, ok);
  });
}

bool readDevices(std::vector<Device> &into, const char *deviceClass) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readDevicesFrom(executor, stats, into, deviceClass ? deviceClass : "", ok);
  });
}

bool readAllocator(Allocator &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readAllocatorFrom(executor, stats, into, ok);
  });
}

bool readThreads(uint64_t process, std::vector<Thread> &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readThreadsFrom(executor, stats, process, into, ok);
  });
}

bool readSpace(const char *target, Space &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readSpaceFrom(executor, stats, target ? target : "", into, ok);
  });
}

bool readNetwork(Network &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readNetworkFrom(executor, stats, into, ok);
  });
}

bool readGuests(std::vector<Guest> &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readGuestsFrom(executor, stats, into, ok);
  });
}

bool readEnergy(Energy &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readEnergyFrom(executor, stats, into, ok);
  });
}

bool readPackage(Package &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readPackageFrom(executor, stats, into, ok);
  });
}

bool readSensors(std::vector<SensorDevice> &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readSensorsFrom(executor, stats, into, ok);
  });
}

bool readGpus(std::vector<Gpu> &into) {
  return withStats([&](base::Executor &executor, rpc::Stats::Client &stats, bool &ok) {
    return readGpusFrom(executor, stats, into, ok);
  });
}

bool read(Snapshot &into, const Wanted &wanted) {
  auto ok = true;

  if (wanted.memory) {
    ok = readMemory(into.memory) && ok;
  }

  // The uptime comes with the processor statistics. Process totals are queried separately and
  // can include work after that timestamp; the result is not an atomic snapshot.
  if (wanted.processors || wanted.processes) {
    ok = readProcessors(into.processors, into.upMicroseconds) && ok;
  }

  if (wanted.performanceLevels && !into.processors.empty()) {
    ok = readPerformanceLevels(into.processors) && ok;
  }

  if (wanted.processes) {
    ok = readProcesses(into.processes) && ok;
  }

  if (wanted.mounts) {
    ok = readMounts(into.mounts) && ok;
  }

  if (wanted.devices) {
    ok = readDevices(into.devices) && ok;
  }

  if (wanted.allocator) {
    ok = readAllocator(into.allocator) && ok;
  }

  if (wanted.network) {
    ok = readNetwork(into.network) && ok;
  }

  if (wanted.energy) {
    ok = readEnergy(into.energy) && ok;
  }

  if (wanted.package) {
    ok = readPackage(into.package) && ok;
  }

  if (wanted.gpus) {
    ok = readGpus(into.gpus) && ok;
  }

  if (wanted.guests) {
    ok = readGuests(into.guests) && ok;
  }

  if (wanted.sensors) {
    ok = readSensors(into.sensors) && ok;
  }

  return ok;
}
} // namespace desktop::stats

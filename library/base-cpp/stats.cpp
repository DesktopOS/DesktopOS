/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Statistics client
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/stats.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stats.capnp.h>
#include <stats.rpc.h>

// The client half of services/stats/stats.capnp.
//
// Here rather than in a library of its own because every program that wants any of it wants it the
// way a program wants the descriptor table: synchronously, from ordinary straight-line code. A
// shared object would mean a soname, an entry in the system libraries, and a NEEDED in every small
// utility, to carry a few hundred lines -- and the C library will want this too, for statfs, for
// sysinfo and for sysconf(_SC_NPROCESSORS_ONLN).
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

base::Task reachService(base::Executor &executor, ChannelHandle bootstrap, ChannelHandle &found) {
  base::rpc::Client registryTransport(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId);
  rpc::ServiceRegistry::Client registry(registryTransport);
  registryTransport.start();

  auto request = registry.openRequest();
  request.setName("stats");

  auto opened = co_await request.send();
  if (opened.ok()) {
    found = opened.handles.service;
  } else {
    base::logError("Could not reach the statistics service: %ld.",
                   static_cast<long>(opened.status()));
  }

  registryTransport.stop();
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
  into.kernelPages = memory.getKernelPages();
  into.pageSize = memory.getPageSize();
  into.faultReclaims = memory.getFaultReclaims();
  into.compressedPages = memory.getCompressedPages();
  into.storePages = memory.getStorePages();
  into.decompressions = memory.getDecompressions();
  into.compression = memory.getCompression();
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
    into.push_back({
        .number = entry.getNumber(),
        .idleMicroseconds = entry.getIdleMicroseconds(),
        .runningProcessId = entry.getRunningProcessId(),
        .idle = entry.getIdle(),
    });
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
          .residentPages = entry.getResidentPages(),
          .privatePages = entry.getPrivatePages(),
          .tablePages = entry.getTablePages(),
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
  into.pool.base = pool.getBase();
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
      // A process that ended since it was listed is the ordinary case rather than a failure, so it
      // is not logged as one; the caller is told false and decides.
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
    // A format that cannot say is an ordinary answer rather than a failure, so it is not logged as
    // one: the caller is told false and decides what to print.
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

  ok = true;
  executor.stop();
}

// The channel, opened once and kept.
//
// Built from an explicit call rather than a static constructor. A constructor here would open the
// statistics service in every program that links this library, which is every program -- see the
// note in library/README.md about what a static constructor in a shared object costs.
class Connection {
public:
  rpc::Stats::Client *client() {
    if (reached_) {
      return stats_.get();
    }
    reached_ = true;

    auto bootstrap = base::bootstrapChannel();
    if (!bootstrap.isValid() || !executor_.valid()) {
      base::logError("No service registry, so nothing to ask about the machine.");
      return nullptr;
    }

    ChannelHandle found;
    executor_.spawn(reachService(executor_, bootstrap, found));
    executor_.run();
    if (!found.isValid()) {
      return nullptr;
    }

    transport_ = std::make_unique<base::rpc::Client>(executor_, found, rpc::Stats::kInterfaceId);
    transport_->start();
    stats_ = std::make_unique<rpc::Stats::Client>(*transport_);
    return stats_.get();
  }

  base::Executor &executor() { return executor_; }

private:
  base::Executor executor_;
  bool reached_ = false;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Stats::Client> stats_;
};

Connection &connection() {
  static Connection instance;
  return instance;
}
} // namespace

bool readMemory(Memory &into) {
  auto *stats = connection().client();
  if (!stats) {
    return false;
  }

  auto ok = false;
  auto &executor = connection().executor();
  executor.spawn(readMemoryFrom(executor, *stats, into, ok));
  executor.run();
  return ok;
}

bool readProcessors(std::vector<Processor> &into, uint64_t &upMicroseconds) {
  auto *stats = connection().client();
  if (!stats) {
    return false;
  }

  auto ok = false;
  auto &executor = connection().executor();
  executor.spawn(readProcessorsFrom(executor, *stats, into, upMicroseconds, ok));
  executor.run();
  return ok;
}

bool readProcesses(std::vector<Process> &into) {
  auto *stats = connection().client();
  if (!stats) {
    return false;
  }

  auto ok = false;
  auto &executor = connection().executor();
  executor.spawn(readProcessesFrom(executor, *stats, into, ok));
  executor.run();
  return ok;
}

bool readMounts(std::vector<Mount> &into) {
  auto *stats = connection().client();
  if (!stats) {
    return false;
  }

  auto ok = false;
  auto &executor = connection().executor();
  executor.spawn(readMountsFrom(executor, *stats, into, ok));
  executor.run();
  return ok;
}

bool readDevices(std::vector<Device> &into, const char *deviceClass) {
  auto *stats = connection().client();
  if (!stats) {
    return false;
  }

  auto ok = false;
  auto &executor = connection().executor();
  executor.spawn(readDevicesFrom(executor, *stats, into, deviceClass ? deviceClass : "", ok));
  executor.run();
  return ok;
}

bool readAllocator(Allocator &into) {
  auto *stats = connection().client();
  if (!stats) {
    return false;
  }

  auto ok = false;
  auto &executor = connection().executor();
  executor.spawn(readAllocatorFrom(executor, *stats, into, ok));
  executor.run();
  return ok;
}

bool readThreads(uint64_t process, std::vector<Thread> &into) {
  auto *stats = connection().client();
  if (!stats) {
    return false;
  }

  auto ok = false;
  auto &executor = connection().executor();
  executor.spawn(readThreadsFrom(executor, *stats, process, into, ok));
  executor.run();
  return ok;
}

bool readSpace(const char *target, Space &into) {
  auto *stats = connection().client();
  if (!stats) {
    return false;
  }

  auto ok = false;
  auto &executor = connection().executor();
  executor.spawn(readSpaceFrom(executor, *stats, target ? target : "", into, ok));
  executor.run();
  return ok;
}

bool read(Snapshot &into, const Wanted &wanted) {
  auto ok = true;

  if (wanted.memory) {
    ok = readMemory(into.memory) && ok;
  }

  // The processors before the processes, because the uptime comes back with them and is what the
  // process times are read against. Taken the other way round, a process could report more time
  // than the machine had been running.
  if (wanted.processors || wanted.processes) {
    ok = readProcessors(into.processors, into.upMicroseconds) && ok;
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

  return ok;
}
} // namespace desktop::stats

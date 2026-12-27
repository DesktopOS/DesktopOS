/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Statistics
 *   Desktop Core Program
 **********************************************************/
#include <base/async.h>
#include <base/channel.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/process.h>
#include <base/system/system.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <gpu.capnp.h>
#include <gpu.rpc.h>
#include <map>
#include <memory>
#include <network.capnp.h>
#include <network.rpc.h>
#include <sensors.capnp.h>
#include <sensors.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stats.capnp.h>
#include <stats.rpc.h>
#include <string>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <vms.capnp.h>
#include <vms.rpc.h>

// Machine statistics.
//
// One place that knows where each answer lives, so a program printing one screen is written against
// one schema rather than four. See services/stats.md for why this is a service rather than a
// mounted tree of generated files.
//
// The correction for in-flight quanta is done here. The kernel charges a thread when it gives up a
// processor, so a program running unpreempted on an idle machine is charged nothing however long it
// runs. Correcting for that here saves every caller from doing it.
namespace desktop::stats {
namespace {

// The result of one kernel query about the processors, and when it was taken.
struct Processors {
  desktop::SystemProcessorInfo entries[desktop::kMaxProcessorInfoCount];
  size_t count = 0;
  uint64_t upMicroseconds = 0;
};

bool readProcessors(Processors &into) {
  into.count = desktop::kMaxProcessorInfoCount;
  auto error = base::systemProcessorInfo(into.entries, &into.count, &into.upMicroseconds);
  if (error != SystemCallError::kSuccess) {
    base::logError("Reading the processors failed with %ld.", static_cast<long>(error));
    return false;
  }

  return true;
}

// How long a processor's current quantum has been running.
uint64_t inFlight(const Processors &processors, size_t index) {
  auto start = processors.entries[index].quantumStart;
  return (processors.upMicroseconds > start) ? (processors.upMicroseconds - start) : 0;
}

// What a process is running now and has not yet been charged for.
uint64_t uncharged(const Processors &processors, uint64_t id) {
  uint64_t total = 0;
  for (size_t index = 0; index < processors.count; ++index) {
    if (processors.entries[index].runningProcessId == id) {
      total += inFlight(processors, index);
    }
  }

  return total;
}

::PressureLevel pressureOf(MemoryPressure pressure) {
  switch (pressure) {
  case MemoryPressure::kNormal:
    return ::PressureLevel::NORMAL;
  case MemoryPressure::kWarning:
    return ::PressureLevel::WARNING;
  case MemoryPressure::kCritical:
    return ::PressureLevel::CRITICAL;
  }

  return ::PressureLevel::NORMAL;
}

::ProcessInfo::Lifecycle stateOf(ProcessListState state) {
  switch (state) {
  case ProcessListState::kRunning:
    return ::ProcessInfo::Lifecycle::RUNNING;
  case ProcessListState::kExiting:
    return ::ProcessInfo::Lifecycle::EXITING;
  case ProcessListState::kExited:
    return ::ProcessInfo::Lifecycle::EXITED;
  }

  return ::ProcessInfo::Lifecycle::EXITED;
}

::ThreadState threadStateOf(ThreadListState state) {
  switch (state) {
  case ThreadListState::kStarting:
    return ::ThreadState::STARTING;
  case ThreadListState::kReady:
    return ::ThreadState::READY;
  case ThreadListState::kRunning:
    return ::ThreadState::RUNNING;
  case ThreadListState::kWaiting:
    return ::ThreadState::WAITING;
  case ThreadListState::kEnding:
    return ::ThreadState::ENDING;
  }

  return ::ThreadState::WAITING;
}

class StatsImplementation : public rpc::Stats::Service {
public:
  StatsImplementation(base::Executor &executor, base::Channel registry)
      : executor_(executor),
        registryTransport_(executor, std::move(registry), rpc::ServiceRegistry::kInterfaceId),
        registry_(registryTransport_) {
    registryTransport_.start();
  }

  base::rpc::Handled memory(MemoryContext context) override {
    desktop::SystemMemoryInfo info = {};
    if (auto error = base::systemMemoryInfo(&info); error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    auto answer = context.results().initMemory();
    answer.setTotalPages(info.totalPages);
    answer.setFreePages(info.freePages);
    answer.setCachedPages(info.cachedPages);
    answer.setDirtyPages(info.dirtyPages);
    answer.setKernelPages(info.kernelPages);
    answer.setPageSize(info.pageSize);
    answer.setPressure(pressureOf(info.pressure));
    answer.setFaultReclaims(info.faultReclaims);
    answer.setCompressedPages(info.compressedPages);
    answer.setStorePages(info.storePages);
    answer.setDecompressions(info.decompressions);
    answer.setCompressions(info.compressions);
    answer.setQuickDecompressions(info.quickDecompressions);
    answer.setIncompressiblePages(info.incompressiblePages);
    answer.setDrops(info.drops);
    answer.setQuickRefetches(info.quickRefetches);
    answer.setUnattributedPages(info.unattributedPages);
    answer.setKernelHeapPages(info.kernelHeapPages);
    answer.setKernelHeapBytesInUse(info.kernelHeapBytesInUse);
    answer.setKernelStackPages(info.kernelStackPages);
    answer.setKernelTablePages(info.kernelTablePages);
    answer.setKernelDevicePages(info.kernelDevicePages);
    answer.setReservedPages(info.reservedPages);
    answer.setLazyPages(info.lazyPages);

    context.reply();
    co_return;
  }

  base::rpc::Handled processors(ProcessorsContext context) override {
    Processors read;
    if (!readProcessors(read)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.results().setUpMicroseconds(read.upMicroseconds);
    auto listed = context.results().initProcessors(static_cast<unsigned>(read.count));
    for (size_t index = 0; index < read.count; ++index) {
      const auto &entry = read.entries[index];
      auto idle = entry.runningProcessId == desktop::kIdleProcessor;

      listed[index].setNumber(entry.number);
      listed[index].setIdle(idle);
      listed[index].setRunningProcessId(idle ? 0 : entry.runningProcessId);

      // An idle processor accumulates uncharged idle time just as a running thread accumulates run
      // time. An idle machine is the common case, so omitting this would understate idle time
      // exactly when it is largest.
      listed[index].setIdleMicroseconds(entry.idleMicroseconds +
                                        (idle ? inFlight(read, index) : 0));

      listed[index].setIpiCalls(entry.ipiCalls);
      listed[index].setPerformanceState(entry.performanceState);
      listed[index].setHardwareRequest(entry.hardwareRequest);
      listed[index].setReferenceMegahertz(entry.referenceMegahertz);
      listed[index].setActiveCycles(entry.activeCycles);
      listed[index].setReferenceCycles(entry.referenceCycles);
      listed[index].setCoreKind(static_cast<::ProcessorInfo::CoreKind>(entry.coreKind));
      listed[index].setCapacity(entry.capacity);

      unsigned performed = 0;
      for (unsigned state = 0; state < desktop::kMaxPerformanceStates; ++state) {
        if (entry.performanceStateMicroseconds[state]) {
          performed = state + 1;
        }
      }
      auto busyIn = listed[index].initPerformanceStateMicroseconds(performed);
      for (unsigned state = 0; state < performed; ++state) {
        busyIn.set(state, entry.performanceStateMicroseconds[state]);
      }

      unsigned used = 0;
      for (unsigned state = 0; state < desktop::kMaxIdleStates; ++state) {
        if (entry.idleStateEntries[state]) {
          used = state + 1;
        }
      }
      auto entered = listed[index].initIdleStateEntries(used);
      auto spent = listed[index].initIdleStateMicroseconds(used);
      for (unsigned state = 0; state < used; ++state) {
        entered.set(state, entry.idleStateEntries[state]);
        spent.set(state, entry.idleStateMicroseconds[state]);
      }
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled performanceLevels(PerformanceLevelsContext context) override {
    desktop::SystemPerformanceLevels levels[desktop::kMaxProcessorInfoCount];
    size_t count = desktop::kMaxProcessorInfoCount;
    if (auto error = base::systemPerformanceLevels(levels, &count);
        error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    auto listed = context.results().initProcessors(static_cast<unsigned>(count));
    for (size_t index = 0; index < count; ++index) {
      listed[index].setProcessor(levels[index].processor);
      listed[index].setHighest(levels[index].highest);
      listed[index].setGuaranteed(levels[index].guaranteed);
      listed[index].setHighestChanged(levels[index].highestChanged);
      listed[index].setGuaranteedChanged(levels[index].guaranteedChanged);
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled energy(EnergyContext context) override {
    desktop::SystemEnergyInfo info = {};
    uint64_t up = 0;
    desktop::SystemCoreEnergy cores[desktop::kMaxProcessorInfoCount];
    size_t count = desktop::kMaxProcessorInfoCount;
    auto error = base::systemEnergyInfo(&info, cores, &count, &up);
    if (error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    context.results().setDomains(info.domains);
    context.results().setPackageMicrojoules(info.package);
    context.results().setCoresMicrojoules(info.cores);
    context.results().setGraphicsMicrojoules(info.graphics);
    context.results().setMemoryMicrojoules(info.memory);
    context.results().setPlatformMicrojoules(info.platform);
    context.results().setUpMicroseconds(up);
    auto listed = context.results().initCores(static_cast<unsigned>(count));
    for (size_t index = 0; index < count; ++index) {
      listed[index].setProcessor(cores[index].processor);
      listed[index].setMicrojoules(cores[index].microjoules);
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled package(PackageContext context) override {
    desktop::SystemPackageInfo info = {};
    uint64_t up = 0;
    if (auto error = base::systemPackageInfo(&info, &up); error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    auto into = context.results().initPackage();
    into.setKnown(info.known);
    into.setCelsius(info.celsius);
    into.setLimitCelsius(info.limitCelsius);
    into.setLimitedBy(info.limitedBy);
    into.setWasLimitedBy(info.wasLimitedBy);
    into.setThrottledMicroseconds(info.throttledMicroseconds);
    into.setBaseMilliwatts(info.baseMilliwatts);
    into.setPeakMilliwatts(info.peakMilliwatts);
    auto limit = [](::PackageInfo::PowerLimit::Builder into, const SystemPowerLimit &from) {
      into.setMilliwatts(from.milliwatts);
      into.setWindowMilliseconds(from.windowMilliseconds);
    };
    limit(into.initSustained(), info.sustained);
    limit(into.initBurst(), info.burst);
    limit(into.initPlatformSustained(), info.platformSustained);
    limit(into.initPlatformBurst(), info.platformBurst);
    auto states = into.initIdleStates(info.idleStateCount);
    for (unsigned index = 0; index < states.size(); ++index) {
      states[index].setState(info.idleStates[index].state);
      states[index].setMicroseconds(info.idleStates[index].microseconds);
    }
    context.results().setUpMicroseconds(up);

    context.reply();
    co_return;
  }

  base::rpc::Handled processes(ProcessesContext context) override {
    desktop::ProcessListEntry entries[desktop::kMaxProcessListBatch];
    size_t reported = desktop::kMaxProcessListBatch;

    auto error = base::processList(context.params().getCursor(), entries, &reported);
    if (error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    // Read after the list rather than before, so the correction never exceeds the interval it
    // corrects: a quantum that began after the list was taken was not charged either.
    Processors read;
    if (!readProcessors(read)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    auto listed = context.results().initProcesses(static_cast<unsigned>(reported));
    for (size_t index = 0; index < reported; ++index) {
      const auto &entry = entries[index];

      listed[index].setId(entry.id);
      listed[index].setParentId(entry.parentId);
      listed[index].setName(kj::StringPtr(entry.name, entry.nameLength));
      listed[index].setState(stateOf(entry.state));
      listed[index].setPriority(entry.priority);
      listed[index].setSystem(entry.system);
      listed[index].setThreads(entry.threadCount);
      listed[index].setProcessorMicroseconds(entry.processorMicroseconds +
                                             uncharged(read, entry.id));
      listed[index].setCreatedMicroseconds(entry.createdNanoseconds / 1000);
      listed[index].setResidentPages(entry.residentPages);
      listed[index].setPrivatePages(entry.privatePages);
      listed[index].setTablePages(entry.tablePages);
      listed[index].setCompressedPages(entry.compressedPages);
      listed[index].setPagesetPages(entry.pagesetPages);
      listed[index].setPagesetCompressedPages(entry.pagesetCompressedPages);
      listed[index].setOwnedPages(entry.ownedPages);
      listed[index].setKernelBytes(entry.kernelBytes);
      listed[index].setLazyPages(entry.lazyPages);
    }

    // One past the last identity reported, since zero is a real identity (the kernel), so a cursor
    // meaning "after this one" could not express the start.
    context.results().setNext(reported ? (entries[reported - 1].id + 1) : 0);
    context.results().setMore(reported == desktop::kMaxProcessListBatch);
    context.reply();
    co_return;
  }

  base::rpc::Handled mounts(MountsContext context) override {
    auto *namespaceTree = co_await reachNamespace();
    if (!namespaceTree) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto answer = co_await namespaceTree->mountsRequest().send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    auto listed = answer.results().getMounts();
    auto into = context.results().initMounts(listed.size());
    for (uint32_t index = 0; index < listed.size(); ++index) {
      into[index].setTarget(listed[index].getTarget());
      into[index].setSource(listed[index].getSource());
      into[index].setFormat(listed[index].getFormat());
      into[index].setService(listed[index].getService());
      into[index].setDevice(listed[index].getDevice());
      into[index].setReadOnly(listed[index].getReadOnly());
      into[index].setLabel(listed[index].getLabel());
      into[index].setIdentifier(listed[index].getIdentifier());
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled threads(ThreadsContext context) override {
    auto id = context.params().getProcess();

    desktop::ThreadListEntry entries[desktop::kMaxProcessListBatch];
    size_t reported = desktop::kMaxProcessListBatch;

    auto error = base::threadList(id, context.params().getCursor(), entries, &reported);
    if (error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    // The same correction as for a process, for the same reason: an unpreempted thread is never
    // charged. A processor's identity names the process, so its in-flight time belongs to whichever
    // thread it is running; there is exactly one per processor.
    Processors read;
    if (!readProcessors(read)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    auto inFlightForProcess = uncharged(read, id);

    auto listed = context.results().initThreads(static_cast<unsigned>(reported));
    for (size_t index = 0; index < reported; ++index) {
      const auto &entry = entries[index];

      listed[index].setId(entry.id);
      listed[index].setPriority(entry.priority);
      listed[index].setAbsolutePriority(entry.absolutePriority);
      listed[index].setServicingPager(entry.servicingPager);
      listed[index].setName(entry.name);
      listed[index].setState(threadStateOf(entry.state));

      // Charged only to the running thread. Of a process's threads only the running one is
      // mid-quantum, and charging every thread would count the same microseconds several times.
      auto running = entry.state == desktop::ThreadListState::kRunning;
      listed[index].setProcessorMicroseconds(entry.processorMicroseconds +
                                             (running ? inFlightForProcess : 0));
    }

    context.results().setNext(reported ? (entries[reported - 1].id + 1) : 0);
    context.results().setMore(reported == desktop::kMaxProcessListBatch);
    context.reply();
    co_return;
  }

  base::rpc::Handled space(SpaceContext context) override {
    auto *namespaceTree = co_await reachNamespace();
    if (!namespaceTree) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto request = namespaceTree->spaceRequest();
    request.setTarget(context.params().getTarget());

    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    auto into = context.results().initSpace();
    into.setBlockSize(answer.results().getBlockSize());
    into.setTotalBlocks(answer.results().getTotalBlocks());
    into.setFreeBlocks(answer.results().getFreeBlocks());
    into.setFiles(answer.results().getFiles());
    into.setDiscardedBlocks(answer.results().getDiscardedBlocks());
    context.reply();
    co_return;
  }

  base::rpc::Handled devices(DevicesContext context) override {
    auto *registry = co_await reachDevices();
    if (!registry) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto request = registry->describeRequest();
    request.setClass(context.params().getClass());

    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    auto listed = answer.results().getDevices();
    auto into = context.results().initDevices(listed.size());
    for (uint32_t index = 0; index < listed.size(); ++index) {
      into[index].setName(listed[index].getName());
      into[index].setClass(listed[index].getClass());
      into[index].setFirmwareName(listed[index].getFirmwareName());
      into[index].setDriver(listed[index].getDriver());
      into[index].setRegisterAddress(listed[index].getRegisterAddress());
      into[index].setRegisterSize(listed[index].getRegisterSize());
      into[index].setInterruptNumber(listed[index].getInterruptNumber());
      into[index].setHasInterrupt(listed[index].getHasInterrupt());

      auto identifiers = listed[index].getIdentifiers();
      auto copied = into[index].initIdentifiers(identifiers.size());
      for (uint32_t at = 0; at < identifiers.size(); ++at) {
        copied.set(at, identifiers[at]);
      }
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled allocator(AllocatorContext context) override {
    desktop::SystemRegionInfo regions[desktop::kMaxRegionInfoCount];
    size_t count = desktop::kMaxRegionInfoCount;
    if (auto error = base::systemRegionInfo(regions, &count); error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    desktop::SystemPoolInfo pool = {};
    if (auto error = base::systemPoolInfo(&pool); error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    desktop::SystemMemoryInfo memory = {};
    base::systemMemoryInfo(&memory);

    auto answer = context.results().initAllocator();
    answer.setPageSize(memory.pageSize);
    answer.setMagazinePages(pool.magazinePages);

    auto listed = answer.initRegions(static_cast<unsigned>(count));
    for (uint32_t index = 0; index < count; ++index) {
      listed[index].setBase(regions[index].base);
      listed[index].setPages(regions[index].pages);
      listed[index].setFreePages(regions[index].freePages);
      listed[index].setReservedPages(regions[index].reservedPages);

      auto blocks = listed[index].initFreeBlocks(desktop::kAllocatorOrderCount);
      for (uint32_t order = 0; order < desktop::kAllocatorOrderCount; ++order) {
        blocks.set(order, regions[index].freeBlocks[order]);
      }
    }

    auto described = answer.initPool();
    described.setPages(pool.pages);
    described.setFreePages(pool.freePages);

    auto blocks = described.initFreeBlocks(desktop::kPoolOrderCount);
    for (uint32_t order = 0; order < desktop::kPoolOrderCount; ++order) {
      blocks.set(order, pool.freeBlocks[order]);
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled network(NetworkContext context) override {
    auto network = co_await reachNetwork();
    if (!network) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto answer = co_await network->client.countersRequest().send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    auto interfaces = answer.results().getInterfaces();
    auto intoInterfaces = context.results().initInterfaces(interfaces.size());
    for (uint32_t index = 0; index < interfaces.size(); ++index) {
      intoInterfaces[index].setName(interfaces[index].getName());
      intoInterfaces[index].setReceivedFrames(interfaces[index].getReceivedFrames());
      intoInterfaces[index].setReceivedBytes(interfaces[index].getReceivedBytes());
      intoInterfaces[index].setReceiveDrops(interfaces[index].getReceiveDrops());
      intoInterfaces[index].setSentFrames(interfaces[index].getSentFrames());
      intoInterfaces[index].setSentBytes(interfaces[index].getSentBytes());
      intoInterfaces[index].setSendDrops(interfaces[index].getSendDrops());
    }

    auto protocols = answer.results().getProtocols();
    auto intoProtocols = context.results().initProtocols(protocols.size());
    for (uint32_t index = 0; index < protocols.size(); ++index) {
      intoProtocols[index].setName(protocols[index].getName());
      intoProtocols[index].setSent(protocols[index].getSent());
      intoProtocols[index].setReceived(protocols[index].getReceived());
      intoProtocols[index].setForwarded(protocols[index].getForwarded());
      intoProtocols[index].setDropped(protocols[index].getDropped());
      intoProtocols[index].setErrors(protocols[index].getErrors());
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled guests(GuestsContext context) override {
    auto manager = co_await reachVmManager();
    if (!manager) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto request = manager->client.guestsRequest();
    request.setProcesses(true);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    context.results().setGuests(answer.results().getGuests());
    context.reply();
    co_return;
  }

  // Each GPU's reading, relayed from its driver. What every GPU reports is gathered before the
  // reply is built, a GPU at a time, since each is a call to its driver.
  base::rpc::Handled gpus(GpusContext context) override {
    auto *registry = co_await reachDevices();
    if (!registry) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto describe = registry->describeRequest();
    describe.setClass("gpu");
    auto described = co_await describe.send();
    if (!described.ok()) {
      context.fail(described.status());
      co_return;
    }

    struct Work {
      std::string application;
      uint64_t submissions = 0, microseconds = 0;
    };
    struct Ring {
      std::string name;
      uint32_t pending = 0;
      uint64_t idle = 0;
      std::vector<Work> work;
    };
    struct Reading {
      std::string name, driver, device;
      bool reports = false;
      uint32_t graphicsClock = 0, fabricClock = 0;
      int8_t busy = -1;
      bool graphicsOn = false;
      std::vector<Ring> rings;
      uint64_t up = 0;
    };
    std::vector<Reading> readings;
    for (auto device : described.results().getDevices()) {
      readings.push_back({.name = device.getName().cStr(), .driver = device.getDriver().cStr()});
    }

    for (auto &reading : readings) {
      auto gpu = co_await reachGpu(*registry, reading.name);
      if (!gpu) {
        continue;
      }
      reading.device = gpu->device;
      auto answer = co_await gpu->client.powerSampleRequest().send();
      reading.up = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                             base::MonotonicClock::now().time_since_epoch())
                                             .count());
      if (!answer.ok()) {
        continue;
      }
      auto results = answer.results();
      reading.reports = true;
      reading.graphicsClock = results.getGraphicsClock();
      reading.fabricClock = results.getFabricClock();
      reading.busy = results.getBusy();
      reading.graphicsOn = results.getGraphicsOn();
      for (auto ring : results.getRings()) {
        Ring into{ring.getName().cStr(), ring.getPending(), ring.getIdleNow(), {}};
        for (auto work : ring.getWork()) {
          into.work.push_back(
              {work.getApplication().cStr(), work.getSubmissions(), work.getMicroseconds()});
        }
        reading.rings.push_back(std::move(into));
      }
    }

    auto listed = context.results().initGpus(static_cast<unsigned>(readings.size()));
    for (unsigned index = 0; index < listed.size(); ++index) {
      const auto &reading = readings[index];
      auto into = listed[index];
      into.setName(reading.name.c_str());
      into.setDriver(reading.driver.c_str());
      into.setDevice(reading.device.c_str());
      into.setReports(reading.reports);
      into.setGraphicsClock(reading.graphicsClock);
      into.setFabricClock(reading.fabricClock);
      into.setBusy(reading.busy);
      into.setGraphicsOn(reading.graphicsOn);
      into.setUpMicroseconds(reading.up);
      auto rings = into.initRings(static_cast<unsigned>(reading.rings.size()));
      for (unsigned at = 0; at < rings.size(); ++at) {
        const auto &ring = reading.rings[at];
        rings[at].setName(ring.name.c_str());
        rings[at].setPending(ring.pending);
        rings[at].setIdleMicroseconds(ring.idle);
        auto work = rings[at].initWork(static_cast<unsigned>(ring.work.size()));
        for (unsigned program = 0; program < work.size(); ++program) {
          work[program].setApplication(ring.work[program].application.c_str());
          work[program].setSubmissions(ring.work[program].submissions);
          work[program].setMicroseconds(ring.work[program].microseconds);
        }
      }
    }

    context.reply();
    co_return;
  }

  // The processors' temperatures, from the kernel, then each device's readings, relayed from its
  // driver. A device that has none now, or whose driver does not answer, is left out.
  base::rpc::Handled sensors(SensorsContext context) override {
    struct Answer {
      std::string name, driver;
      rpc::Sensors::ReadResponse response;
    };
    std::vector<Answer> answers;
    if (auto *registry = co_await reachDevices()) {
      auto describe = registry->describeRequest();
      describe.setClass("sensors");
      auto described = co_await describe.send();
      if (described.ok()) {
        for (auto device : described.results().getDevices()) {
          answers.push_back({device.getName().cStr(), device.getDriver().cStr(), {}});
        }
      }

      for (auto &answer : answers) {
        if (auto device = co_await reachDevice(*registry, sensors_, answer.name)) {
          answer.response = co_await device->client.readRequest().send();
        }
      }
    }
    std::erase_if(answers, [](const Answer &answer) {
      return !answer.response.ok() || !answer.response.results().getReadings().size();
    });

    auto temperatures = processorTemperatures();
    auto own = temperatures.empty() ? 0u : 1u;
    auto devices = context.results().initDevices(own + static_cast<unsigned>(answers.size()));
    if (own) {
      devices[0].setName("processor");
      devices[0].setDevice("Processor");
      auto readings = devices[0].initReadings(static_cast<unsigned>(temperatures.size()));
      for (unsigned index = 0; index < readings.size(); ++index) {
        const auto &from = temperatures[index];
        readings[index].setName(from.name.c_str());
        readings[index].setKind(::SensorKind::TEMPERATURE);
        readings[index].setValue(int64_t{from.celsius} * 1000);
        readings[index].setHasHigh(true);
        readings[index].setHigh(int64_t{from.limit} * 1000);
      }
    }
    for (unsigned index = 0; index < answers.size(); ++index) {
      const auto &answer = answers[index];
      auto into = devices[own + index];
      into.setName(answer.name.c_str());
      into.setDriver(answer.driver.c_str());
      into.setDevice(answer.response.results().getDevice());
      into.setReadings(answer.response.results().getReadings());
    }

    context.reply();
    co_return;
  }

private:
  struct Temperature {
    std::string name;
    int32_t celsius = 0;
    int32_t limit = 0;
  };

  // The package's and each processor's, where the kernel reports them.
  static std::vector<Temperature> processorTemperatures() {
    std::vector<Temperature> found;
    desktop::SystemPackageInfo package = {};
    uint64_t up = 0;
    if ((base::systemPackageInfo(&package, &up) == SystemCallError::kSuccess) &&
        (package.known & kPackageTemperature)) {
      found.push_back({"Package", package.celsius, package.limitCelsius});
    }

    desktop::SystemProcessorTemperature processors[desktop::kMaxProcessorInfoCount];
    size_t count = desktop::kMaxProcessorInfoCount;
    if (base::systemProcessorTemperatures(processors, &count) == SystemCallError::kSuccess) {
      for (size_t index = 0; index < count; ++index) {
        const auto &each = processors[index];
        found.push_back(
            {"Processor " + std::to_string(each.processor), each.celsius, each.limitCelsius});
      }
    }
    return found;
  }

  // A connection to a device, opened through the Device Manager on first use and kept. Opened again
  // once its driver has ended. Shared, as the network connection is, so a caller's call still
  // waiting keeps the connection it was made on.
  template <typename Interface> struct DeviceConnection {
    DeviceConnection(base::Executor &executor, base::Channel channel)
        : transport(executor, std::move(channel), Interface::kInterfaceId), client(transport) {
      transport.start();
    }

    base::rpc::Client transport;
    typename Interface::Client client;

    // What its driver calls the device, for a GPU.
    std::string device;
  };

  // By the Device Manager's name for each device.
  template <typename Interface>
  using DeviceConnections = std::map<std::string, std::shared_ptr<DeviceConnection<Interface>>>;

  template <typename Interface>
  base::Async<std::shared_ptr<DeviceConnection<Interface>>>
  reachDevice(rpc::DeviceRegistry::Client &registry, DeviceConnections<Interface> &kept,
              const std::string &name) {
    if (auto found = kept.find(name);
        found != kept.end() && !base::connectionLost(found->second->transport)) {
      co_return found->second;
    }
    kept.erase(name);

    auto request = registry.openRequest();
    request.setName(name.c_str());
    auto opened = co_await request.send();
    if (!opened.ok()) {
      base::logError("Could not open %s: %ld.", name.c_str(), static_cast<long>(opened.status()));
      co_return nullptr;
    }

    auto device =
        std::make_shared<DeviceConnection<Interface>>(executor_, opened.handles.device.take());
    kept[name] = device;
    co_return device;
  }

  base::Async<std::shared_ptr<DeviceConnection<rpc::Gpu>>>
  reachGpu(rpc::DeviceRegistry::Client &registry, const std::string &name) {
    auto gpu = co_await reachDevice(registry, gpus_, name);
    if (gpu && gpu->device.empty()) {
      auto capabilities = co_await gpu->client.capabilitiesRequest().send();
      if (capabilities.ok()) {
        gpu->device = capabilities.results().getDevice().cStr();
      }
    }
    co_return gpu;
  }

  // The network service connection, kept like the namespace connection but opened again once the
  // network service has ended, which starts it again (see library/loader.md#when-a-service-ends).
  // Shared, so a caller's call still waiting keeps the connection it was made on.
  struct NetworkConnection {
    NetworkConnection(base::Executor &executor, base::Channel channel)
        : transport(executor, std::move(channel), rpc::Network::kInterfaceId), client(transport) {
      transport.start();
    }

    base::rpc::Client transport;
    rpc::Network::Client client;
  };

  base::Async<std::shared_ptr<NetworkConnection>> reachNetwork() {
    if (networkReached_ && !(network_ && base::connectionLost(network_->transport))) {
      co_return network_;
    }
    network_.reset();
    networkReached_ = true;

    auto request = registry_.openRequest();
    request.setName("network");

    auto opened = co_await request.send();
    if (!opened.ok()) {
      base::logError("Could not reach the network service: %ld.",
                     static_cast<long>(opened.status()));
      co_return nullptr;
    }

    network_ = std::make_shared<NetworkConnection>(executor_, opened.handles.service.take());
    co_return network_;
  }

  // The connection to VmManager, kept like the network service's.
  struct VmManagerConnection {
    VmManagerConnection(base::Executor &executor, base::Channel channel)
        : transport(executor, std::move(channel), rpc::VmManager::kInterfaceId), client(transport) {
      transport.start();
    }

    base::rpc::Client transport;
    rpc::VmManager::Client client;
  };

  base::Async<std::shared_ptr<VmManagerConnection>> reachVmManager() {
    if (vmManager_ && !base::connectionLost(vmManager_->transport)) {
      co_return vmManager_;
    }
    vmManager_.reset();

    auto request = registry_.openRequest();
    request.setName("vms");

    auto opened = co_await request.send();
    if (!opened.ok()) {
      base::logError("Could not reach VmManager: %ld.", static_cast<long>(opened.status()));
      co_return nullptr;
    }

    vmManager_ = std::make_shared<VmManagerConnection>(executor_, opened.handles.service.take());
    co_return vmManager_;
  }

  // The Device Manager connection, opened and kept like the namespace connection.
  base::Async<rpc::DeviceRegistry::Client *> reachDevices() {
    if (devicesReached_) {
      co_return devicesClient_.get();
    }
    devicesReached_ = true;

    auto request = registry_.openRequest();
    request.setName("devices");

    auto opened = co_await request.send();
    if (!opened.ok()) {
      base::logError("Could not reach the Device Manager: %ld.",
                     static_cast<long>(opened.status()));
      co_return nullptr;
    }

    devicesTransport_ = std::make_unique<base::rpc::Client>(
        executor_, opened.handles.service.take(), rpc::DeviceRegistry::kInterfaceId);
    devicesClient_ = std::make_unique<rpc::DeviceRegistry::Client>(*devicesTransport_);
    devicesTransport_->start();
    co_return devicesClient_.get();
  }

  // The namespace connection, opened on first use and kept.
  //
  // Kept because reopening a channel per query would cost a message to the Loader each time.
  // Answers are not cached; see the note at the top of the schema.
  base::Async<rpc::Vfs::Client *> reachNamespace() {
    if (namespaceReached_) {
      co_return namespaceClient_.get();
    }
    namespaceReached_ = true;

    auto request = registry_.openRequest();
    request.setName("vfs");

    auto opened = co_await request.send();
    if (!opened.ok()) {
      base::logError("Could not reach the namespace: %ld.", static_cast<long>(opened.status()));
      co_return nullptr;
    }

    namespaceTransport_ = std::make_unique<base::rpc::Client>(
        executor_, opened.handles.service.take(), rpc::Vfs::kInterfaceId);
    namespaceClient_ = std::make_unique<rpc::Vfs::Client>(*namespaceTransport_);
    namespaceTransport_->start();
    co_return namespaceClient_.get();
  }

  base::Executor &executor_;
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;

  bool namespaceReached_ = false;
  std::unique_ptr<base::rpc::Client> namespaceTransport_;
  std::unique_ptr<rpc::Vfs::Client> namespaceClient_;

  bool devicesReached_ = false;
  std::unique_ptr<base::rpc::Client> devicesTransport_;
  std::unique_ptr<rpc::DeviceRegistry::Client> devicesClient_;

  bool networkReached_ = false;
  std::shared_ptr<NetworkConnection> network_;

  std::shared_ptr<VmManagerConnection> vmManager_;

  DeviceConnections<rpc::Gpu> gpus_;
  DeviceConnections<rpc::Sensors> sensors_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, StatsImplementation &service)
      : executor_(executor), service_(service) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::Stats::Server>(
        executor_, context.paramHandles.client.take(), service_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  StatsImplementation &service_;
  std::vector<std::unique_ptr<rpc::Stats::Server>> callers_;
};
} // namespace
} // namespace desktop::stats

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();

  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  auto registryChannel = desktop::base::connectRegistry();

  try {
    desktop::stats::StatsImplementation service(executor, std::move(registryChannel));
    desktop::stats::ProviderImplementation provided(executor, service);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();

    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The statistics service stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

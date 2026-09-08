/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Statistics
 *   Desktop Core Program
 **********************************************************/
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/process.h>
#include <base/system/system.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stats.capnp.h>
#include <stats.rpc.h>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// What the machine says about itself.
//
// One place that knows where each answer lives, so that a program printing one screen is written
// against one schema rather than four. See services/stats.md for why this is a service and not a
// mounted tree of generated files.
//
// **The correction for the quantum in flight is done here.** The kernel charges a thread when it
// gives a processor up, so a program alone on a machine with nothing to preempt it is charged
// nothing however long it runs. Every caller would otherwise have to know that and undo it, which
// is exactly the kind of arithmetic a single place for an answer exists to hold.
namespace desktop::stats {
namespace {

// What one call to the kernel about the processors came back with, and the moment it describes.
struct Processors {
  desktop::SystemProcessorInfo entries[desktop::kMaxProcessorInfoCount];
  size_t count = 0;
  uint64_t upMicroseconds = 0;
};

bool readProcessors(Processors &into) {
  auto error = base::systemProcessorInfo(into.entries, desktop::kMaxProcessorInfoCount,
                                         &into.upMicroseconds, &into.count);
  if (error != SystemCallError::kSuccess) {
    base::logError("Reading the processors failed with %ld.", static_cast<long>(error));
    return false;
  }

  return true;
}

// How long the quantum a processor is in the middle of has been running.
uint64_t inFlight(const Processors &processors, size_t index) {
  auto start = processors.entries[index].quantumStart;
  return (processors.upMicroseconds > start) ? (processors.upMicroseconds - start) : 0;
}

// What a process is running now and has not been charged for.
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
  StatsImplementation(base::Executor &executor, ChannelHandle bootstrap)
      : executor_(executor),
        registryTransport_(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId),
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
    answer.setKernelPages(info.kernelPages);
    answer.setPageSize(info.pageSize);
    answer.setPressure(pressureOf(info.pressure));
    answer.setFaultReclaims(info.faultReclaims);
    answer.setCompressedPages(info.compressedPages);
    answer.setStorePages(info.storePages);
    answer.setDecompressions(info.decompressions);
    answer.setCompression(info.compression != 0);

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

      // A processor idle now has been accumulating idle time it has not been charged for, in
      // exactly the way a running thread has. An idle machine is the common case, so leaving this
      // out would understate idle time precisely when it is largest.
      listed[index].setIdleMicroseconds(entry.idleMicroseconds +
                                        (idle ? inFlight(read, index) : 0));
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled processes(ProcessesContext context) override {
    desktop::ProcessListEntry entries[desktop::kMaxProcessListBatch];
    size_t reported = 0;

    auto error = base::processList(context.params().getCursor(), entries,
                                   desktop::kMaxProcessListBatch, &reported);
    if (error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    // Read after the list rather than before it, so that the correction is never larger than the
    // interval it is correcting: a quantum that began after the list was taken is one whose process
    // had not been charged for it either.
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
      listed[index].setResidentPages(entry.residentPages);
      listed[index].setPrivatePages(entry.privatePages);
      listed[index].setTablePages(entry.tablePages);
    }

    // One past the last identity reported, because zero is a real identity here -- it is the kernel
    // -- so a cursor meaning "after this one" could not name the start.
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
    size_t reported = 0;

    auto error = base::threadList(id, context.params().getCursor(), entries,
                                  desktop::kMaxProcessListBatch, &reported);
    if (error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    // The same correction a process gets, and the same reason for it: a thread nothing preempts is
    // never charged. A processor's identity names the process, so what is in flight there belongs
    // to whichever of its threads is the one running -- which is the thread the processor's
    // quantum is for, and there is exactly one per processor.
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
      listed[index].setState(threadStateOf(entry.state));

      // Charged to the running thread and to no other. A process may have several threads and only
      // the running one is in the middle of a quantum; giving every thread the process's in-flight
      // time would report the same microseconds several times over.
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
    size_t count = 0;
    if (auto error = base::systemRegionInfo(regions, desktop::kMaxRegionInfoCount, &count);
        error != SystemCallError::kSuccess) {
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
    described.setBase(pool.base);
    described.setPages(pool.pages);
    described.setFreePages(pool.freePages);

    auto blocks = described.initFreeBlocks(desktop::kPoolOrderCount);
    for (uint32_t order = 0; order < desktop::kPoolOrderCount; ++order) {
      blocks.set(order, pool.freeBlocks[order]);
    }

    context.reply();
    co_return;
  }

private:
  // The Device Manager, opened and kept for the reason the namespace is.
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

    devicesTransport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service,
                                                            rpc::DeviceRegistry::kInterfaceId);
    devicesClient_ = std::make_unique<rpc::DeviceRegistry::Client>(*devicesTransport_);
    devicesTransport_->start();
    co_return devicesClient_.get();
  }

  // The namespace, opened on the first call that needs it and kept afterwards.
  //
  // Kept because a channel is a connection and reopening one per question would be a message to the
  // Loader per question. What is *not* kept is the answer: see the note at the top of the schema.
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

    namespaceTransport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service,
                                                              rpc::Vfs::kInterfaceId);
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
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, StatsImplementation &service)
      : executor_(executor), service_(service) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server =
        std::make_unique<rpc::Stats::Server>(executor_, context.paramHandles.client, service_);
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
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  try {
    desktop::stats::StatsImplementation service(executor, bootstrap);
    desktop::stats::ProviderImplementation provided(executor, service);
    desktop::rpc::Provider::Server server(executor, provider, provided);
    server.start();

    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The statistics service stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Stopped answering, which should not have happened.");
  return 1;
}

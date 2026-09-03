/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Statistics
 *   Desktop Core Program
 **********************************************************/
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/process.h>
#include <base/system/system.h>
#include <exception>
#include <memory>
#include <service_registry.rpc.h>
#include <stats.capnp.h>
#include <stats.rpc.h>
#include <vector>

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

class StatsImplementation : public rpc::Stats::Service {
public:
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
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  try {
    desktop::stats::StatsImplementation service;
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

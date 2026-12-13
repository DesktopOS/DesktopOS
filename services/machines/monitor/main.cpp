/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The monitor of a Linux guest
 *   Desktop Machines Service
 **********************************************************/
#include "../agent.h"
#include "../machines.h"
#include "machine.h"
#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/handle.h>
#include <base/system/system.h>
#include <base/timer.h>
#include <base/vfs.h>
#include <base/waiters.h>
#include <chrono>
#include <errno.h>
#include <fcntl.h>
#include <filesystem.rpc.h>
#include <machines.rpc.h>
#include <memory>
#include <optional>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// Runs one guest for the Machines service, which starts it with a channel to ask on: the guest and
// what to start in it, then each session to pass to the guest's agent, and whether to end. On a
// second channel it answers what the guest is doing. See services/machines.md.
namespace desktop::machines::monitor {
namespace {

// With no session, connection to a server in it or running container, the guest is paused after
// kPause and ended after kStop, as long as it has used less than kBusy of a processor over each
// kCheck, the interval this is looked at. See services/machines.md#idle-guests.
constexpr auto kPause = std::chrono::seconds(30);
constexpr auto kStop = std::chrono::minutes(5);
constexpr auto kCheck = std::chrono::seconds(10);
constexpr auto kBusy = std::chrono::milliseconds(200);

// How long pausing waits for the agent to reclaim, and then for Linux to report what that freed.
constexpr auto kReclaimWait = std::chrono::seconds(10);
constexpr auto kReportWait = std::chrono::seconds(3);
// How long Linux is given to unplug the memory it does not need as it pauses, looked at each
// kUnplugCheck.
constexpr auto kUnplugWait = std::chrono::seconds(5);
constexpr auto kUnplugCheck = std::chrono::milliseconds(250);

// How long a status waits for the agent's list of processes, after which it gives the last.
constexpr auto kListWait = std::chrono::seconds(1);

// When the host's memory is critically short, Linux is asked to give up what it has available
// beyond this, and how long it is given to say what that is.
constexpr uint64_t kReserve = uint64_t{128} << 20;
constexpr auto kStatisticsWait = std::chrono::seconds(1);

uint64_t nanoseconds(clockid_t clock) {
  timespec time = {};
  clock_gettime(clock, &time);
  return static_cast<uint64_t>(time.tv_sec) * 1000000000 + static_cast<uint64_t>(time.tv_nsec);
}

template <typename Duration> uint64_t inNanoseconds(Duration duration) {
  return static_cast<uint64_t>(std::chrono::nanoseconds(duration).count());
}

// Opens Linux's disk, making it kDiskSize long the first time, with a File channel on it that holes
// are punched through. Without it Linux starts with no disk, and keeps nothing.
void openDisk(Configuration &configuration) {
  auto file = open(kLinuxDisk, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  struct stat status = {};
  if ((file < 0) || (fstat(file, &status) != 0) ||
      ((status.st_size == 0) && (ftruncate(file, static_cast<off_t>(kDiskSize)) != 0))) {
    base::logWarning("Linux's disk could not be opened (%s): it will keep nothing.",
                     strerror(errno));
    if (file >= 0) {
      close(file);
    }
    return;
  }
  configuration.disk = file;
  configuration.diskSize = status.st_size ? static_cast<uint64_t>(status.st_size) : kDiskSize;

  base::Channel root;
  uint64_t device = 0;
  if (vfs::openRoot(root, device) != SystemCallError::kSuccess) {
    return;
  }
  base::rpc::Client transport(std::move(root), rpc::Directory::kInterfaceId);
  rpc::Directory::Client directory(transport);
  auto opened = vfs::openPath(directory, kLinuxDisk, device);
  if (opened.ok() && opened.file.valid()) {
    configuration.holes = opened.file.release();
  }
}

class Monitor final : public rpc::MachineGuest::Service {
public:
  Monitor(base::Executor &executor, base::rpc::Client &transport)
      : executor_(executor), host_(transport), changed_(executor) {}

  base::Task run() {
    ProcessHandle payer;
    if (base::handleDuplicate(kCurrentProcess, ProcessRights::kCharge | ProcessRights::kTransfer,
                              &payer) != SystemCallError::kSuccess) {
      base::logError("The monitor could not name itself as the guest's payer.");
      Machine::stop(1);
    }
    auto request = host_.startRequest();
    request.handles.payer = base::Process(payer);
    auto answer = co_await request.send();
    if (!answer.ok() ||
        (static_cast<SystemCallError>(answer.results().getStatus()) != SystemCallError::kSuccess)) {
      // The service knows why, and says so to whoever asked for the guest.
      Machine::stop(1);
    }
    auto results = answer.results();
    Configuration configuration;
    configuration.guest = GuestHandle(static_cast<uint64_t>(answer.handles.guest.release()));
    configuration.memory = answer.handles.memory.release();
    configuration.kernel = answer.handles.kernel.release();
    configuration.kernelSize = results.getKernelSize();
    configuration.image = answer.handles.image.release();
    configuration.imageSize = results.getImageSize();
    configuration.processors = results.getProcessors();
    configuration.bytes = results.getBytes();
    configuration.most = results.getMost();
    configuration.user = results.getUser();
    for (auto folder : results.getFolders()) {
      configuration.folders.push_back({folder.getPath().cStr(), folder.getWrite()});
    }
    configuration.network = (results.getLocal() ? agent::kReachLocal : 0) |
                            (results.getInternet() ? agent::kReachInternet : 0);
    openDisk(configuration);
    processors_ = configuration.processors;
    machine_ = std::make_unique<Machine>(configuration);
    machine_->reclaimed = [this](uint64_t freed) {
      executor_.post([this, freed] {
        ++reclaims_;
        freed_ = freed;
        changed_.notify();
      });
    };
    machine_->listed = [this](std::string_view payload) {
      executor_.post([this, payload = std::string(payload)] {
        listed(payload);
        ++lists_;
        changed_.notify();
      });
    };
    if (!machine_->start()) {
      Machine::stop(1);
    }
    if (shared_) {
      machine_->share(std::move(*shared_));
      shared_.reset();
    }

    executor_.spawn(idle());
    executor_.spawn(pressure());
    for (;;) {
      auto next = host_.nextRequest();
      auto given = co_await next.send();
      if (!given.ok()) {
        // The service has gone, and with it every caller.
        Machine::stop(0);
      }
      ++received_;
      auto kind = virtio::Session::kCommand;
      const char *wanted = "a command";
      switch (given.results().getKind()) {
      case ::SessionKind::FILES:
        kind = virtio::Session::kFiles;
        wanted = "its files";
        break;
      case ::SessionKind::DOCKER:
        kind = virtio::Session::kDocker;
        wanted = "Docker";
        break;
      default:
        break;
      }
      if (machine_->paused()) {
        machine_->resume();
        base::logDebug("Linux resumed for %s.", wanted);
      }
      machine_->sockets().add(given.handles.session.release(), kind);
    }
  }

  base::rpc::Handled status(StatusContext context) override {
    // A paused guest keeps the list it had.
    auto listing = context.params().getProcesses();
    if (listing && machine_ && !machine_->paused()) {
      // Linux's statistics come back while the list is awaited.
      machine_->refresh();
      auto lists = lists_;
      if (machine_->listProcesses()) {
        auto deadline = nanoseconds(CLOCK_MONOTONIC) + inNanoseconds(kListWait);
        executor_.spawn(wake(kListWait));
        while ((lists_ == lists) && (nanoseconds(CLOCK_MONOTONIC) < deadline)) {
          co_await changed_;
        }
      }
    }

    auto guest = context.results().initGuest();
    guest.setProcessors(processors_);
    if (machine_) {
      guest.setBytes(machine_->bytes());
      guest.setMost(machine_->most());
      guest.setPaused(machine_->paused());
      guest.setBallooned(uint64_t{machine_->ballooned()} * 4096);
      auto statistics = machine_->statistics();
      guest.setTotal(statistics.total);
      guest.setFree(statistics.free);
      guest.setAvailable(statistics.available);
      guest.setCaches(statistics.caches);
      auto processes = guest.initProcesses(listing ? static_cast<unsigned>(processes_.size()) : 0);
      for (unsigned i = 0; i < processes.size(); ++i) {
        const auto &process = processes_[i];
        processes[i].setId(process.id);
        processes[i].setParent(process.parent);
        processes[i].setName(process.name);
        processes[i].setProcessorMicroseconds(process.microseconds);
        processes[i].setResident(process.resident);
      }
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled share(ShareContext context) override {
    std::vector<virtio::SharedFolder> folders;
    for (auto folder : context.params().getFolders()) {
      folders.push_back({folder.getPath().cStr(), folder.getWrite()});
    }
    // Asked before the guest is made, it replaces what MachineHost.start gave, which is older.
    if (machine_) {
      machine_->share(std::move(folders));
    } else {
      shared_ = std::move(folders);
    }
    context.reply();
    co_return;
  }

private:
  base::Task idle() {
    auto timer = base::Timer::create();
    auto used = nanoseconds(CLOCK_PROCESS_CPUTIME_ID);
    for (;;) {
      timer.setAfter(kCheck);
      co_await base::Awaitable(executor_, timer.handle());
      auto now = nanoseconds(CLOCK_PROCESS_CPUTIME_ID);
      auto busy = now - used >= inNanoseconds(kBusy);
      used = now;
      auto &sockets = machine_->sockets();
      if (sockets.sessions() || busy) {
        continue;
      }
      auto quiet = nanoseconds(CLOCK_MONOTONIC) - sockets.idleSince();
      if (quiet >= inNanoseconds(kStop)) {
        auto request = host_.stopRequest();
        request.setReceived(received_);
        auto answer = co_await request.send();
        if (answer.ok() && answer.results().getGranted()) {
          base::logInfo("Linux stopped, having run no command for %lld minutes.",
                        static_cast<long long>(kStop.count()));
          Machine::stop(0);
        }
        continue;
      }
      if (machine_->paused() || (quiet < inNanoseconds(kPause))) {
        continue;
      }

      // Smallest first: what Linux can free goes back to the host before its processors stop.
      auto received = received_;
      auto activity = sockets.activity();
      auto reclaims = reclaims_;
      uint64_t freed = 0;
      if (machine_->reclaim(0)) {
        auto deadline = nanoseconds(CLOCK_MONOTONIC) + inNanoseconds(kReclaimWait);
        executor_.spawn(wake(kReclaimWait));
        while ((reclaims_ == reclaims) && (nanoseconds(CLOCK_MONOTONIC) < deadline)) {
          co_await changed_;
        }
        freed = (reclaims_ != reclaims) ? freed_ : 0;
      }
      // Linux's memory figures as it pauses, which a paused guest's status gives.
      machine_->refresh();
      timer.setAfter(kReportWait);
      co_await base::Awaitable(executor_, timer.handle());
      // Then what it plugged in and does not need, as much as it unplugs in kUnplugWait.
      auto before = machine_->bytes();
      if (machine_->shrink()) {
        auto deadline = nanoseconds(CLOCK_MONOTONIC) + inNanoseconds(kUnplugWait);
        while (machine_->shrinking() && (nanoseconds(CLOCK_MONOTONIC) < deadline)) {
          timer.setAfter(kUnplugCheck);
          co_await base::Awaitable(executor_, timer.handle());
        }
        machine_->settle();
        base::logDebug("Linux unplugged %llu MiB.",
                       static_cast<unsigned long long>((before - machine_->bytes()) >> 20));
        machine_->refresh();
        timer.setAfter(kReportWait);
        co_await base::Awaitable(executor_, timer.handle());
      }
      used = nanoseconds(CLOCK_PROCESS_CPUTIME_ID);
      if ((received_ != received) || sockets.sessions() || (sockets.activity() != activity)) {
        continue;
      }
      machine_->pause();
      // A connection to a server in Linux counted, or a files session used, as the guest paused,
      // which resumed it already or found it running.
      if (sockets.sessions() || (sockets.activity() != activity)) {
        machine_->resume();
        continue;
      }
      base::logInfo("Linux paused, having run no command for %lld seconds; it freed %llu MiB.",
                    static_cast<long long>(quiet / 1000000000),
                    static_cast<unsigned long long>(freed >> 20));
    }
  }

  // Asks Linux for memory as the host runs short of it: what it can reclaim without stalling, and
  // when memory is critically short, all it has available but kReserve too. Nothing is asked of a
  // paused guest, which gave back what it could as it paused.
  base::Task pressure() {
    PressureHandle pressure;
    if (base::systemPressureObject(&pressure) != SystemCallError::kSuccess) {
      base::logWarning("The memory pressure object could not be had, so Linux is not asked for "
                       "memory when it is short.");
      co_return;
    }
    base::OwnedHandle held(pressure);
    auto wanted = kSignalPressureWarning | kSignalPressureCritical;
    for (;;) {
      base::Awaitable change(executor_, pressure, wanted);
      if (co_await change != SystemCallError::kSuccess) {
        co_return;
      }
      auto level = change.observed();
      if (level & kSignalPressureNormal) {
        wanted = kSignalPressureWarning | kSignalPressureCritical;
        machine_->balloon(0);
        continue;
      }
      auto critical = (level & kSignalPressureCritical) != 0;
      wanted = kSignalPressureNormal | (critical ? 0 : kSignalPressureCritical);
      if (machine_->paused()) {
        continue;
      }
      machine_->reclaim(0);
      if (!critical) {
        continue;
      }
      machine_->refresh();
      auto timer = base::Timer::create();
      timer.setAfter(kStatisticsWait);
      co_await base::Awaitable(executor_, timer.handle());
      auto statistics = machine_->statistics();
      if (!statistics.known || (statistics.available <= kReserve)) {
        continue;
      }
      auto pages = machine_->ballooned() + (statistics.available - kReserve) / 4096;
      machine_->balloon(static_cast<uint32_t>(std::min<uint64_t>(pages, machine_->bytes() / 4096)));
      base::logInfo("Memory is critically short: Linux is asked for %llu MiB.",
                    static_cast<unsigned long long>((statistics.available - kReserve) >> 20));
    }
  }

  // Keeps a ProcessList's processes, unless it is malformed.
  void listed(const std::string &payload) {
    agent::Reader reader(reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
    std::vector<Process> list;
    auto count = reader.u32();
    for (uint32_t i = 0; (i < count) && !reader.failed(); ++i) {
      Process process;
      process.id = reader.u32();
      process.parent = reader.u32();
      process.microseconds = reader.u64() / 1000;
      process.resident = reader.u64();
      process.name = std::string(reader.text());
      list.push_back(std::move(process));
    }
    if (!reader.failed()) {
      processes_ = std::move(list);
    }
  }

  // Wakes whatever waits on changed_ after `after`, which then looks at the time.
  base::Task wake(std::chrono::nanoseconds after) {
    auto timer = base::Timer::create();
    timer.setAfter(after);
    co_await base::Awaitable(executor_, timer.handle());
    changed_.notify();
  }

  base::Executor &executor_;
  rpc::MachineHost::Client host_;
  std::unique_ptr<Machine> machine_;
  std::optional<std::vector<virtio::SharedFolder>> shared_;
  uint32_t processors_ = 0;
  uint64_t received_ = 0;

  // The agent's answers to Reclaim, counted, and the last one; and its lists of processes,
  // counted, and the last.
  base::Waiters changed_;
  uint64_t reclaims_ = 0;
  uint64_t freed_ = 0;
  struct Process {
    uint32_t id = 0;
    uint32_t parent = 0;
    uint64_t microseconds = 0;
    uint64_t resident = 0;
    std::string name;
  };
  uint64_t lists_ = 0;
  std::vector<Process> processes_;
};
} // namespace
} // namespace desktop::machines::monitor

int main(int, char *[]) {
  using namespace desktop;
  auto channel = base::takeStartupHandle(machines::kHostStartupHandle);
  auto status = base::takeStartupHandle(machines::kGuestStartupHandle);
  if (!channel.isValid() || !status.isValid()) {
    base::logError("The monitor is started by the Machines service.");
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    base::logError("Could not create an executor.");
    return 1;
  }
  try {
    base::rpc::Client transport(executor,
                                base::Channel(ChannelHandle(static_cast<uint64_t>(channel))),
                                rpc::MachineHost::kInterfaceId);
    transport.start();
    machines::monitor::Monitor monitor(executor, transport);
    rpc::MachineGuest::Server server(
        executor, base::Channel(ChannelHandle(static_cast<uint64_t>(status))), monitor);
    server.start();
    executor.spawn(monitor.run());
    executor.run();
  } catch (const std::exception &thrown) {
    base::logError("The monitor stopped: %s.", thrown.what());
  }
  return 1;
}

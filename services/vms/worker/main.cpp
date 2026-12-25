/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The worker of a Linux guest
 *   Desktop VM Manager
 **********************************************************/
#include "../agent.h"
#include "../vmmanager.h"
#include "applications.h"
#include "bridge.h"
#include "controllers.h"
#include "gpu.h"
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
#include <memory>
#include <optional>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vms.rpc.h>

// Runs one guest for VmManager, which starts it with a channel to ask on: the guest and
// what to start in it, then each session to pass to the guest's agent, and whether to end. On a
// second channel it answers what the guest is doing. See services/vms.md.
namespace desktop::vms::worker {
namespace {

// With no session, connection to a server in it or running container, the guest is paused and later
// saved, after the delays VmHost.rules gives, as long as it has used less than kBusy of a
// processor, and not the GPU, over each kCheck, the interval this is looked at. See
// services/vms.md#idle-guests.
constexpr auto kCheck = std::chrono::seconds(10);
constexpr auto kBusy = std::chrono::milliseconds(200);

// How long pausing waits for the agent to reclaim, and then for Linux to report what that freed.
constexpr auto kReclaimWait = std::chrono::seconds(10);
constexpr auto kReportWait = std::chrono::seconds(3);
// How long Linux is given to unplug the memory it does not need as it pauses, looked at each
// kUnplugCheck.
constexpr auto kUnplugWait = std::chrono::seconds(5);
constexpr auto kUnplugCheck = std::chrono::milliseconds(250);

// The least memory Linux is to give back because programs on the host have taken it.
constexpr uint64_t kLeastExcess = uint64_t{32} << 20;

// How long the window bridge is given to say which windows Linux has open, once a guest has
// resumed.
constexpr auto kWindowsWait = std::chrono::seconds(5);

// How long saving waits for the agent to ready Linux to be saved.
constexpr auto kSavingWait = std::chrono::seconds(30);

// How long a status waits for the agent's list of processes, after which it gives the last.
constexpr auto kListWait = std::chrono::seconds(1);

// When the host's memory is critically short, Linux is asked to give up what it has available
// beyond this, and how long it is given to say what that is.
constexpr uint64_t kReserve = uint64_t{128} << 20;
constexpr auto kStatisticsWait = std::chrono::seconds(1);

// More than the longest time zone's rules.
constexpr size_t kMostZone = 32 << 10;

uint64_t nanoseconds(clockid_t clock) {
  timespec time = {};
  clock_gettime(clock, &time);
  return static_cast<uint64_t>(time.tv_sec) * 1000000000 + static_cast<uint64_t>(time.tv_nsec);
}

template <typename Duration> uint64_t inNanoseconds(Duration duration) {
  return static_cast<uint64_t>(std::chrono::nanoseconds(duration).count());
}

// Opens Linux's disk, at `path`, making it kDiskSize long the first time, with a File channel on it
// that holes are punched through. Without it Linux starts with no disk, and keeps nothing.
void openDisk(const std::string &path, Configuration &configuration) {
  auto file = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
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
  auto opened = vfs::openPath(directory, path, device);
  if (opened.ok() && opened.file.valid()) {
    configuration.holes = opened.file.release();
  }
}

// The Zone message that gives the agent the time zone `name`, or UTC if none of that name is
// installed (services/time.md#the-database).
std::string agentZone(std::string name) {
  std::string rules(kMostZone, 0);
  auto file = (name.find("..") == std::string::npos)
                  ? open((std::string(kZoneDirectory) + "/" + name).c_str(), O_RDONLY | O_CLOEXEC)
                  : -1;
  auto size = (file < 0) ? -1 : read(file, rules.data(), rules.size());
  if (file >= 0) {
    close(file);
  }
  rules.resize(static_cast<size_t>(std::max<ssize_t>(size, 0)));
  if (!rules.starts_with("TZif")) {
    base::logWarning("The time zone %s could not be read, so Linux has UTC.", name.c_str());
    name = "UTC";
    rules.clear();
  }
  return agent::Writer(agent::Type::kZone).text(name).text(rules).finish();
}

class Worker final : public rpc::VmGuest::Service {
public:
  Worker(base::Executor &executor, base::rpc::Client &transport)
      : executor_(executor), host_(transport), changed_(executor),
        bridge_(executor,
                {[this](size_t windows) {
                   windows_ = windows;
                   showing();
                 },
                 [this] { return forward(); }, [this](uint32_t number) { return buffer(number); },
                 [this](std::string name) { return applications_.entryFor(std::move(name)); },
                 [this] { changed_.notify(); }, exchange_, tray_}),
        tray_(executor, {[this](size_t icons) {
                           icons_ = icons;
                           showing();
                         },
                         [this](std::vector<std::string> names) {
                           return applications_.entryAmong(std::move(names));
                         }}),
        controllers_(executor,
                     [this](ChannelHandle channel) {
                       machine_->sockets().add(channel, virtio::Session::kController);
                     }),
        applications_(executor),
        exchange_(executor, [this](Exchange::Folders folders) { share(std::move(folders)); }) {}

  base::Task run() {
    ProcessHandle payer;
    if (base::handleDuplicate(kCurrentProcess, ProcessRights::kCharge | ProcessRights::kTransfer,
                              &payer) != SystemCallError::kSuccess) {
      base::logError("The worker could not name itself as the guest's payer.");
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
    exchange_.places.setHostHome(results.getHome().cStr());
    Exchange::Folders folders;
    for (auto folder : results.getFolders()) {
      folders.push_back({folder.getPath().cStr(), folder.getWrite()});
    }
    // Asked before this answer came, VmGuest.share gave what is newer.
    if (!asked_) {
      exchange_.setFolders(std::move(folders));
    }
    configuration.folders = std::move(shared_);
    // Given hosts, Linux tries whatever it likes, and the network service keeps it to them.
    auto internet = results.getInternet() || results.getHosts().size();
    configuration.network =
        (results.getLocal() ? agent::kReachLocal : 0) | (internet ? agent::kReachInternet : 0);
    if (results.getIsolated()) {
      applications_.keepNone();
      if (!results.getInternet()) {
        std::vector<std::string> hosts;
        for (auto host : results.getHosts()) {
          hosts.emplace_back(host.cStr());
        }
        exchange_.confine(std::move(hosts));
      }
    }
    state_ = results.getState().cStr();
    // Before Linux starts, so that the first program in it has the time zone.
    (void)co_await nextRules();
    configuration.zone = agentZone(zone_);
    openDisk(state_ + kDiskName, configuration);
    configuration.gpu = HostGpu::open();
    if (configuration.gpu) {
      bridge_.setLayouts(configuration.gpu->layouts());
    }
    processors_ = configuration.processors;
    component_ = results.getComponent();

    // The guest saved when it was last idle resumes, once. Otherwise Linux as it was saved when it
    // first started does, and the first start saves it.
    SavedGuest saved;
    auto guest = state_ + kGuestStateName;
    auto resuming = Machine::openSaved(guest.c_str(), configuration, component_, true, saved);
    if (resuming || (access(guest.c_str(), F_OK) == 0)) {
      (void)unlink(guest.c_str());
    }
    // What a save that the computer's stop cut short had written (Machine::save).
    (void)unlink((guest + ".new").c_str());
    auto first = std::string(kImageFolder) + kImageStateName;
    auto image =
        !resuming && Machine::openSaved(first.c_str(), configuration, component_, false, saved);
    resuming = resuming || image;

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
    machine_->saving = [this] {
      executor_.post([this] {
        ++savings_;
        changed_.notify();
      });
    };
    machine_->told = [this](agent::Type type, std::string_view payload) {
      executor_.post([this, type, payload = std::string(payload)] {
        if (type == agent::Type::kHello) {
          applications_.start();
        } else if (type == agent::Type::kApplication) {
          applications_.add(payload);
        } else if (type == agent::Type::kApplications) {
          applications_.all();
        } else {
          told(type, payload);
        }
      });
    };
    machine_->bridged = [this](ChannelHandle channel) {
      executor_.post([this, channel = std::make_shared<base::Channel>(channel)] {
        bridge_.connect(std::move(*channel));
      });
    };
    machine_->commanded = [this](ChannelHandle channel) {
      executor_.post([this, channel = std::make_shared<base::Channel>(channel)] {
        executor_.spawn(command(std::move(*channel)));
      });
    };
    if (!machine_->start(resuming ? &saved : nullptr)) {
      // What could not be resumed is not tried again.
      if (image) {
        (void)co_await imaged(false);
      }
      Machine::stop(1);
    }
    if (resuming && !image) {
      windowsDue_ = nanoseconds(CLOCK_MONOTONIC) + inNanoseconds(kWindowsWait);
      executor_.spawn(wake(kWindowsWait));
    }
    ready_ = true;
    changed_.notify();
    executor_.spawn(rules());
    executor_.spawn(pressure());
    // Before any session is taken, after which the service does not take what is saved.
    if (!resuming) {
      co_await saveImage();
    }
    executor_.spawn(idle());
    controllers_.start();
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
      case ::SessionKind::SERVER:
        kind = virtio::Session::kServer;
        wanted = "a connection to its server";
        break;
      default:
        break;
      }
      // While the computer sleeps, what comes waits for it to wake.
      if (machine_->paused() && !asleep_) {
        resume();
        base::logDebug("Linux resumed for %s.", wanted);
      }
      machine_->sockets().add(given.handles.session.release(), kind, given.results().getPort(),
                              given.results().getIpv6());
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
    Exchange::Folders folders;
    for (auto folder : context.params().getFolders()) {
      folders.push_back({folder.getPath().cStr(), folder.getWrite()});
    }
    asked_ = true;
    exchange_.setFolders(std::move(folders));
    context.reply();
    co_return;
  }

  base::rpc::Handled controller(ControllerContext context) override {
    controllers_.add(context.paramHandles.device.take());
    context.reply();
    co_return;
  }

  base::rpc::Handled returns(ReturnsContext context) override {
    std::string window = context.params().getWindow().cStr();
    std::string application = context.params().getApplication().cStr();
    while (!ready_) {
      co_await changed_;
    }
    while (!bridge_.asked() && (nanoseconds(CLOCK_MONOTONIC) < windowsDue_)) {
      co_await changed_;
    }
    auto open = bridge_.has(window);
    if (!open && !application.empty()) {
      bridge_.expect(std::move(application), std::move(window));
    }
    context.results().setOpen(open);
    context.reply();
    co_return;
  }

  base::rpc::Handled sleep(SleepContext context) override {
    auto sleeping = context.params().getSleeping();
    if (machine_ && (sleeping != asleep_)) {
      if (sleeping) {
        ranAsleep_ = !machine_->paused();
        pause();
        base::logDebug("Linux paused as the computer sleeps.");
      } else if (ranAsleep_ || machine_->sockets().sessions()) {
        resume();
        base::logDebug("Linux resumed as the computer woke.");
      }
    }
    asleep_ = sleeping;
    context.reply();
    co_return;
  }

  base::rpc::Handled save(SaveContext context) override {
    auto stopping = context.params().getStopping();
    // One being saved for idleness ends as it would have.
    auto ending = stopping || !machine_ || saving_ || !machine_->sockets().sessions();
    context.results().setEnding(ending);
    context.reply();
    if (!ending) {
      co_return;
    }
    stopping_ = true;
    keep_ = keep_ && context.params().getKeep();
    changed_.notify();
    // Linux has not started.
    if (!machine_) {
      Machine::stop(0);
    }
    // An idle save under way goes on as this one would.
    if (!saving_) {
      (void)co_await saveGuest(0);
    }
    co_return;
  }

private:
  // Stops the guest's processors, and runs them again.
  void pause() {
    machine_->pause();
    controllers_.setPaused(true);
  }
  void resume() {
    machine_->resume();
    controllers_.setPaused(false);
  }

  // Saves the guest as kGuestStateName and ends the worker, or says why not and returns false. Once
  // the guest has been unused for `quiet` nanoseconds, it is not saved while Linux has connections
  // open or programs with contexts on the GPU, or unless the agent has readied Linux and the
  // service grants that no session comes. Told to end, as when the computer stops, it is saved
  // whatever it holds, and without the agent if the agent does not answer; or where it is not to be
  // kept, ends once Linux has written back its disk. See services/vms.md#saved-guests.
  base::Async<bool> saveGuest(uint64_t quiet) {
    if (!stopping_ && !machine_->saveable()) {
      base::logInfo("Linux was not saved: it has connections open, or programs that use the GPU.");
      co_return false;
    }
    saving_ = true;
    auto refuse = [this](const char *why) {
      base::logInfo("Linux was not saved: %s.", why);
      saving_ = false;
      changed_.notify();
      return false;
    };
    // Saving runs the guest, which the idle rules pause again if it is not saved.
    resume();
    auto savings = savings_;
    if (machine_->askSave(restoring_)) {
      auto deadline = nanoseconds(CLOCK_MONOTONIC) + inNanoseconds(kSavingWait);
      executor_.spawn(wake(kSavingWait));
      while ((savings_ == savings) && (nanoseconds(CLOCK_MONOTONIC) < deadline)) {
        co_await changed_;
      }
    }
    auto timer = base::Timer::create();
    if (savings_ != savings) {
      // What Linux dropped is reported free, and so not saved.
      timer.setAfter(kReportWait);
      co_await base::Awaitable(executor_, timer.handle());
    } else if (!stopping_) {
      co_return refuse("its agent did not answer");
    }

    // Once the service grants it, no session comes, and the worker ends. As the computer stops,
    // the service gives no more.
    auto request = host_.stopRequest();
    request.setReceived(received_);
    auto ports = machine_->ports();
    auto listed = request.initPorts(static_cast<unsigned>(ports.size()));
    for (unsigned index = 0; index < listed.size(); ++index) {
      listed.set(index, ports[index]);
    }
    auto answer = co_await request.send();
    if (!stopping_ && (!answer.ok() || !answer.results().getGranted())) {
      co_return refuse("a session came");
    }
    pause();
    if (!keep_) {
      base::logInfo("Linux stopped, as it is not to be kept.");
      Machine::stop(0);
    }
    auto saved = machine_->save((state_ + kGuestStateName).c_str(), component_);
    if (stopping_) {
      if (saved) {
        base::logInfo("Linux was saved as it was told to end.");
      } else {
        base::logWarning("Linux was told to end, and could not be saved.");
      }
    } else if (saved) {
      base::logInfo("Linux was saved, having run no command for %llu seconds.",
                    static_cast<unsigned long long>(quiet / 1000000000));
    } else {
      base::logWarning("Linux stopped, having run no command for %llu seconds: it could not be "
                       "saved.",
                       static_cast<unsigned long long>(quiet / 1000000000));
    }
    Machine::stop(0);
    co_return true;
  }

  // Has Linux unplug up to `most` bytes of what it plugged in and does not need, as much as it does
  // in kUnplugWait, and says whether it was asked.
  base::Async<bool> unplug(uint64_t most) {
    if (unplugging_) {
      co_return false;
    }
    auto before = machine_->bytes();
    if (!machine_->shrink(most)) {
      co_return false;
    }
    unplugging_ = true;
    auto timer = base::Timer::create();
    auto deadline = nanoseconds(CLOCK_MONOTONIC) + inNanoseconds(kUnplugWait);
    while (machine_->shrinking() && (nanoseconds(CLOCK_MONOTONIC) < deadline)) {
      timer.setAfter(kUnplugCheck);
      co_await base::Awaitable(executor_, timer.handle());
    }
    machine_->settle();
    unplugging_ = false;
    auto after = machine_->bytes();
    base::logDebug("Linux unplugged %llu MB.",
                   static_cast<unsigned long long>((before - std::min(before, after)) >> 20));
    co_return true;
  }

  // Has Linux unplug what it does not need of the memory it was let have, where programs on the
  // host have taken that memory since: Linux would fill it without asking, and the host would end
  // the worker. Looked at each kCheck, and as the host runs short.
  base::Task takeBack() {
    if (takingBack_ || machine_->paused() || saving_ || stopping_ ||
        (machine_->excess() < kLeastExcess)) {
      co_return;
    }
    takingBack_ = true;
    // What it has free, which it says a moment later.
    machine_->refresh();
    auto timer = base::Timer::create();
    timer.setAfter(kStatisticsWait);
    co_await base::Awaitable(executor_, timer.handle());
    if (auto excess = machine_->excess()) {
      (void)co_await unplug(excess);
    }
    takingBack_ = false;
  }

  base::Task idle() {
    auto timer = base::Timer::create();
    auto used = nanoseconds(CLOCK_PROCESS_CPUTIME_ID);
    for (;;) {
      timer.setAfter(kCheck);
      co_await base::Awaitable(executor_, timer.handle());
      executor_.spawn(takeBack());
      auto spent = nanoseconds(CLOCK_PROCESS_CPUTIME_ID);
      auto drew = machine_->drew();
      auto playing = machine_->playing();
      auto busy = drew || playing || (spent - used >= inNanoseconds(kBusy));
      if (busy) {
        base::logDebug("Linux is busy: it used %llu ms of a processor%s%s.",
                       static_cast<unsigned long long>((spent - used) / 1000000),
                       drew ? ", and drew" : "", playing ? ", and plays sound" : "");
      }
      used = spent;
      auto &sockets = machine_->sockets();
      if (asleep_ || stopping_ || saving_ || sockets.sessions() || busy) {
        continue;
      }
      auto now = nanoseconds(CLOCK_MONOTONIC);
      auto quiet = now - sockets.idleSince();
      if (save_ && (quiet >= save_) && (now - refused_ >= save_)) {
        if (!co_await saveGuest(quiet)) {
          refused_ = nanoseconds(CLOCK_MONOTONIC);
        }
        continue;
      }
      if (machine_->paused() || !pause_ || (quiet < pause_)) {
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
      if (co_await unplug(~uint64_t{0})) {
        machine_->refresh();
        timer.setAfter(kReportWait);
        co_await base::Awaitable(executor_, timer.handle());
      }
      used = nanoseconds(CLOCK_PROCESS_CPUTIME_ID);
      if (asleep_ || stopping_ || saving_ || (received_ != received) || sockets.sessions() ||
          (sockets.activity() != activity)) {
        base::logDebug("Linux came into use as it was to pause.");
        continue;
      }
      pause();
      // A connection to a server in Linux counted, or a files session used, as the guest paused,
      // which resumed it already or found it running.
      if (sockets.sessions() || (sockets.activity() != activity)) {
        resume();
        continue;
      }
      base::logInfo("Linux paused, having run no command for %lld seconds; it freed %llu MB.",
                    static_cast<long long>(quiet / 1000000000),
                    static_cast<unsigned long long>(freed >> 20));
    }
  }

  // Shares folders with Linux in place of those shared before, or once there is a guest.
  void share(Exchange::Folders folders) {
    if (machine_) {
      machine_->share(std::move(folders));
    } else {
      shared_ = std::move(folders);
    }
  }

  // The agent's word of where the user's home directory is, or a program's request for a link to be
  // opened.
  void told(agent::Type type, const std::string &payload) {
    agent::Reader reader(reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
    if (type == agent::Type::kHome) {
      std::string home(reader.text());
      if (!reader.failed()) {
        exchange_.places.setLinuxHome(std::move(home));
      }
    } else if (type == agent::Type::kOpenLink) {
      auto request = reader.u32();
      std::string link(reader.text());
      if (!reader.failed()) {
        executor_.spawn(openLink(request, std::move(link)));
      }
    }
  }

  base::Task openLink(uint32_t request, std::string link) {
    // What opens comes forward where a person is using the program that ran the command.
    (void)co_await forward();
    machine_->linkOpened(request, co_await exchange_.open(std::move(link)));
  }

  // A guest with a window open, or a tray icon on the bar, is in use, and runs.
  void showing() {
    auto open = windows_ > 0;
    machine_->windows(open || icons_);
    if (open != shows_) {
      shows_ = open;
      executor_.spawn(tellShowing(open));
    }
    if ((open || icons_) && machine_->paused() && !asleep_) {
      resume();
    }
  }

  base::Task tellShowing(bool open) {
    auto request = host_.showingRequest();
    request.setOpen(open);
    (void)co_await request.send();
  }

  base::Async<bool> forward() {
    auto answer = co_await host_.forwardRequest().send();
    co_return answer.ok() && answer.results().getAllowed();
  }

  base::Async<base::Channel> buffer(uint32_t number) {
    struct Answer {
      explicit Answer(base::Executor &executor) : given(executor) {}
      base::Waiters given;
      bool ready = false;
      base::Channel channel;
    };
    auto answer = std::make_shared<Answer>(executor_);
    machine_->shareBuffer(number, [this, answer](base::Channel channel) {
      executor_.post(
          [answer, channel = std::make_shared<base::Channel>(std::move(channel))]() mutable {
            answer->channel = std::move(*channel);
            answer->ready = true;
            answer->given.notify();
          });
    });
    while (!answer->ready) {
      co_await answer->given;
    }
    co_return std::move(answer->channel);
  }

  // Gives the service a command of the host's that a program in Linux runs.
  base::Task command(base::Channel channel) {
    auto request = host_.desktopRequest();
    request.handles.session = std::move(channel);
    (void)co_await request.send();
  }

  // Keeps pause_, save_, how Linux's programs look and its time zone as VmHost.rules gives them.
  base::Task rules() {
    for (auto had = zone_; co_await nextRules(); had = zone_) {
      if (zone_ != had) {
        machine_->setZone(agentZone(zone_));
      }
    }
  }

  // Takes the rules once they are not those it has, and says whether it could.
  base::Async<bool> nextRules() {
    auto request = host_.rulesRequest();
    request.setKnown(knownRules_);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return false;
    }
    knownRules_ = answer.results().getGeneration();
    pause_ = answer.results().getPause() * 1000000;
    save_ = answer.results().getSave() * 1000000;
    auto fonts = answer.results().getFonts();
    bridge_.setAppearance({answer.results().getDark(), fonts.getUi(), fonts.getUiSize(),
                           fonts.getMonospace(), fonts.getMonospaceSize()});
    zone_ = answer.results().getZone().cStr();
    restoring_ = answer.results().getRestore();
    bridge_.setRestoring(restoring_);
    co_return true;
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
      executor_.spawn(takeBack());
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
      base::logInfo("Memory is critically short: Linux is asked for %llu MB.",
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

  // Tells the service that Linux was saved as it first starts, or that what is could not be
  // resumed.
  base::Async<bool> imaged(bool saved) {
    auto request = host_.imageRequest();
    request.setSaved(saved);
    co_return (co_await request.send()).ok();
  }

  // Saves Linux as it first says Hello, before it mounts anything, for later starts to resume; then
  // lets it go on.
  base::Async<bool> saveImage() {
    auto savings = savings_;
    auto deadline = nanoseconds(CLOCK_MONOTONIC) + inNanoseconds(kSavingWait);
    executor_.spawn(wake(kSavingWait));
    while ((savings_ == savings) && (nanoseconds(CLOCK_MONOTONIC) < deadline)) {
      co_await changed_;
    }
    if (savings_ == savings) {
      base::logWarning("Linux was not saved as it started: its agent did not answer.");
    } else {
      pause();
      if (machine_->save((state_ + kImageStateName).c_str(), component_) && co_await imaged(true)) {
        base::logInfo("Linux was saved as it started, for later starts to resume.");
      }
      resume();
    }
    machine_->answer();
    co_return true;
  }

  // Wakes whatever waits on changed_ after `after`, which then looks at the time.
  base::Task wake(std::chrono::nanoseconds after) {
    auto timer = base::Timer::create();
    timer.setAfter(after);
    co_await base::Awaitable(executor_, timer.handle());
    changed_.notify();
  }

  base::Executor &executor_;
  rpc::VmHost::Client host_;
  std::unique_ptr<Machine> machine_;
  // What is shared with Linux as the guest is made, and whether VmGuest.share has said.
  std::vector<virtio::SharedFolder> shared_;
  bool asked_ = false;
  uint32_t processors_ = 0;
  uint64_t received_ = 0;

  // Whether the computer sleeps, and whether the guest ran as it went to sleep.
  bool asleep_ = false;
  bool ranAsleep_ = false;

  // How long the guest goes unused before it is paused and before it is saved, in nanoseconds, 0
  // for never.
  uint64_t pause_ = inNanoseconds(std::chrono::seconds(30));
  uint64_t save_ = inNanoseconds(std::chrono::minutes(5));

  // The time zone's name, and the generation of the rules that gave it and the two above.
  std::string zone_;
  uint64_t knownRules_ = 0;

  // The Linux component's files, as VmHost.start names them; the agent's answers to Save,
  // counted; when a save was last not made, which waits save_ before the next; whether one is
  // under way; and whether the worker was told to end, as when the computer stops, which saves the
  // guest whatever it holds.
  uint64_t component_ = 0;
  uint64_t savings_ = 0;
  uint64_t refused_ = 0;
  bool saving_ = false;
  bool stopping_ = false;

  // Whether the guest runs, until when the window bridge may yet say which windows it has open, by
  // the monotonic clock, and whether windows come back after a restart (VmHost.rules).
  bool ready_ = false;
  uint64_t windowsDue_ = 0;
  bool restoring_ = true;

  // Whether unplug and takeBack run, which wait.
  bool unplugging_ = false;
  bool takingBack_ = false;

  // The folder of the guest's disk and saved state, and whether the guest is saved as it is told to
  // end.
  std::string state_;
  bool keep_ = true;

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

  // The windows of Linux's programs, and whether one is open, as VmManager was told; and the game
  // controllers Linux has.
  Bridge bridge_;
  Tray tray_;
  // How many windows of Linux's are open and tray icons on the bar, and whether the service was
  // told that one of the windows is.
  size_t windows_ = 0;
  size_t icons_ = 0;
  bool shows_ = false;
  Controllers controllers_;
  Applications applications_;
  Exchange exchange_;
};
} // namespace
} // namespace desktop::vms::worker

int main(int, char *[]) {
  using namespace desktop;
  auto channel = base::takeStartupHandle(vms::kHostStartupHandle);
  auto status = base::takeStartupHandle(vms::kGuestStartupHandle);
  if (!channel.isValid() || !status.isValid()) {
    base::logError("The worker is started by VmManager.");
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
                                rpc::VmHost::kInterfaceId);
    transport.start();
    vms::worker::Worker worker(executor, transport);
    rpc::VmGuest::Server server(
        executor, base::Channel(ChannelHandle(static_cast<uint64_t>(status))), worker);
    server.start();
    executor.spawn(worker.run());
    executor.run();
  } catch (const std::exception &thrown) {
    base::logError("The worker stopped: %s.", thrown.what());
  }
  return 1;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Machines service
 *   Desktop Machines Service
 **********************************************************/
#include "machines.h"
#include "docker.h"
#include "servers.h"
#include "volume.h"
#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/files.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/guest.h>
#include <base/system/handle.h>
#include <base/timer.h>
#include <base/username.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <capnp/message.h>
#include <chrono>
#include <cmath>
#include <deque>
#include <errno.h>
#include <fcntl.h>
#include <filesystem.rpc.h>
#include <filesystem/format.h>
#include <filesystem/view.h>
#include <filesystem/volume.h>
#include <limits.h>
#include <loader.rpc.h>
#include <machines.rpc.h>
#include <memory>
#include <optional>
#include <policy.rpc.h>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>
#include <vfs.rpc.h>

// Starts the Linux guest's monitor when a command is asked for, and gives it the guest, the files
// to start, and each command's session; serves the Linux user's home directory as a volume, and
// relays programs' connections to Docker's socket to the engine in Linux, which start the guest
// too. See services/machines.md.
namespace desktop::machines::service {
namespace {

// The name the namespace reaches the volume of Linux's files by, and its source there.
constexpr char kFileSystemService[] = "filesystem.linux";
constexpr char kHomeSource[] = "linux";

// The name programs reach Docker's engine by, which /dev/docker opens
// (services/local-sockets.md#service-sockets).
constexpr char kDockerService[] = "machines.docker";

// The scope Power opens the service with (`machines:power`), which may say the computer sleeps or
// stops.
constexpr std::string_view kPowerScope = "power";

// How long the computer's stopping waits for the guests to be saved.
constexpr auto kSavingWait = std::chrono::seconds(60);

// The guest's memory: it starts with up to kStartMemory and may grow to half the computer's, and
// to at least kLeastMemory. Its pages cost nothing until the guest touches them.
constexpr uint64_t kLeastMemory = uint64_t{512} << 20;
constexpr uint64_t kStartMemory = uint64_t{1} << 30;

// The person's home directory, in and above which a git work tree's root is not looked for: a
// repository of their settings there would share all of it.
constexpr char kHome[] = "/User/Home";

// `directory` as the host resolves it, links and all, or empty if it is not one.
std::string resolve(const std::string &directory) {
  char resolved[PATH_MAX];
  if (!filesystem::view::checkPath(directory) || !realpath(directory.c_str(), resolved)) {
    return {};
  }
  return filesystem::view::normal(resolved);
}

// The folder to share for a command run in `path`, a resolved directory: the root of the git work
// tree it is in, below the home directory, or itself. Empty for one a file view may not hold. See
// services/machines.md#shared-folders.
std::string folderFor(const std::string &path) {
  if (path.empty() || filesystem::view::withheld(path)) {
    return {};
  }
  for (auto candidate = path;
       !filesystem::view::withheld(candidate) && !filesystem::view::same(candidate, kHome);) {
    struct stat status = {};
    if (lstat((candidate + "/.git").c_str(), &status) == 0) {
      return candidate;
    }
    auto slash = candidate.rfind('/');
    if ((slash == 0) || (slash == std::string::npos)) {
      break;
    }
    candidate.resize(slash);
  }
  return path;
}

// Whether one of `folders` holds `path`.
bool holdsPath(const std::vector<std::pair<std::string, bool>> &folders, const std::string &path) {
  return std::ranges::any_of(
      folders, [&](const auto &folder) { return filesystem::view::holds(folder.first, path); });
}

class Machines;

// How long the guest goes unused before it is paused and before it is saved, in milliseconds, 0 for
// never, as `system.linux` has them; and how many times they have changed.
struct Rules {
  uint64_t generation = 0;
  uint64_t pause = 0;
  uint64_t save = 0;
};

// A monitor, from its start until it ends, and the sessions given to it.
class Monitor final : public rpc::MachineHost::Service {
public:
  explicit Monitor(Machines &machines) : machines_(machines) {}

  base::rpc::Handled start(StartContext context) override;
  base::rpc::Handled next(NextContext context) override;
  base::rpc::Handled stop(StopContext context) override;
  base::rpc::Handled rules(RulesContext context) override;

  // Answers the monitor's wait for the idle rules to change.
  void changed(const Rules &rules);

  // Gives the monitor a new session, and answers its caller with the other end.
  void give(rpc::Machines::Service::RunContext context);

  // Gives the monitor a session's channel, of `kind`; for a server's connection, the port it was
  // made to and whether over IPv6.
  void pass(base::Channel session, ::SessionKind kind, uint32_t port = 0, bool ipv6 = false);

  // Answers callers waiting for the guest with `status`.
  void fail(SystemCallError status);

  std::unique_ptr<rpc::MachineHost::Server> server;
  base::Process process;
  // The session its launch answered with, once launched, by which its view is widened.
  uint64_t session = 0;
  // The monitor's own server, which says what the guest is doing.
  std::shared_ptr<base::rpc::Client> guest;

  // The folders shared with Linux, which the monitor's view holds, and whether each may be
  // changed.
  std::vector<std::pair<std::string, bool>> folders;

  // Whether Linux may reach the local network and the internet, which the monitor was given.
  bool local = false;
  bool internet = false;

  // The guest has been made; until then callers wait.
  bool started = false;
  std::vector<rpc::Machines::Service::RunContext> waiting;

  // Whether the monitor has agreed to end, after which it is given nothing, and whether it has.
  bool ending = false;
  bool exited = false;

  // The ports Linux's servers listened on as the monitor agreed to end.
  std::vector<uint32_t> ports;

private:
  Machines &machines_;
  struct Queued {
    base::Channel session;
    ::SessionKind kind;
    uint32_t port;
    bool ipv6;
  };
  std::deque<Queued> queued_;
  std::optional<NextContext> asking_;
  std::optional<RulesContext> waitingForRules_;
  uint64_t given_ = 0;
};

class Machines final : public rpc::Machines::Service {
public:
  explicit Machines(base::Executor &executor) : executor_(executor) {}

  // The idle rules, followed from the first asked for on.
  const Rules &rules();

  base::rpc::Handled run(RunContext context) override;
  base::rpc::Handled guests(GuestsContext context) override;
  // Power's alone (PowerCaller).
  base::rpc::Handled sleeping(SleepingContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled stopping(StoppingContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // Pauses each guest as the computer is about to sleep, or resumes each, one at a time.
  base::rpc::Handled sleep(SleepingContext context);

  // Saves each guest as the computer is about to stop, and holds what would start one or give it a
  // session until told the computer goes on.
  base::rpc::Handled stop(StoppingContext context);
  bool stoppingComputer() const { return stopping_; }

  // Serves a caller, with `power` Power, which may say the computer sleeps.
  void connect(base::Channel channel, bool power);

  // A monitor's guest could not be had, for `status`, as Machines.run says.
  void failed(SystemCallError status) {
    failure_ = status;
    ++failures_;
  }

  // The monitor that is no longer the one to give sessions to.
  void retire(Monitor &monitor) {
    if (current_ == &monitor) {
      current_ = nullptr;
    }
    changed_.notify();
  }

  // A monitor has its guest: the volume of Linux's files is there from now on, and what waits for
  // a guest to watch its directories in goes on.
  void guestStarted();

  // A files session to the guest, started for it with `start` if it is not running; none if it
  // could not be had, or without `start`, if no guest is running.
  base::Async<std::shared_ptr<FilesLink>> openFiles(bool start);

  // Mounts the volume of Linux's files under /Volumes, once.
  base::Task attach();

  // Relays a program's connection to Docker's socket (docker.h).
  void docker(base::Channel client);

  // A session of `kind` to the guest, which is started for it if it is not running, or why there is
  // none, as Machines.run says; for a server's connection, the port it was made to and whether over
  // IPv6.
  base::Async<std::pair<SystemCallError, base::Channel>>
  openSession(::SessionKind kind, uint32_t port = 0, bool ipv6 = false);

  // The volume, once made, and whether the namespace has it.
  filesystem::Volume *home() const { return home_.get(); }

  // Keeps `ports`, those a guest being saved has servers on; and listens on those kept, if that
  // guest is still saved.
  void keepPorts(const std::vector<uint32_t> &ports);
  void listenSaved();

private:
  // What is approved for Linux.
  struct Access {
    std::vector<std::pair<std::string, bool>> folders;
    bool local = false;
    bool internet = false;
  };

  base::Async<SystemCallError> launch(Monitor &monitor);
  Monitor *makeMonitor();
  base::Async<bool> begin(Monitor *started);
  base::Async<Access> approved();
  base::Async<bool> share(std::string folder);
  base::Async<bool> shareBound(std::string path);
  bool held(Monitor *monitor) const {
    return std::ranges::any_of(monitors_, [&](const auto &each) { return each.get() == monitor; });
  }
  base::Task watch(Monitor *monitor);
  void readRules();

  base::Executor &executor_;
  std::unique_ptr<base::rpc::Client> loader_;
  std::vector<std::unique_ptr<rpc::Machines::Server>> callers_;
  std::vector<std::unique_ptr<rpc::Machines::Service>> powerCallers_;
  std::vector<std::unique_ptr<Monitor>> monitors_;
  Monitor *current_ = nullptr;

  // Notified as each launch ends, which a folder shared meanwhile waits for; and as a monitor has
  // its guest or no longer gives sessions.
  base::Waiters launched_{executor_};
  base::Waiters changed_{executor_};

  // Why a guest last could not be had, and how many times one could not.
  SystemCallError failure_ = SystemCallError::kSuccess;
  uint64_t failures_ = 0;

  // Whether the computer is about to stop, from Machines.stopping, until which what would start a
  // guest or give it a session waits.
  bool stopping_ = false;
  base::Async<bool> holdWhileStopping();

  // Notifies changed_ after `after`.
  base::Task wake(std::chrono::nanoseconds after);

  // The volume of Linux's files and its format, made at the first attach, and whether the namespace
  // has mounted it or is being asked to. A guest starting tries again where it would not.
  std::unique_ptr<filesystem::Volume> home_;
  HomeFormat *format_ = nullptr;
  bool attaching_ = false;
  bool attached_ = false;

  // Where a saved guest's servers listened.
  SavedServers servers_{executor_, [this](uint32_t port, bool ipv6) {
                          return openSession(::SessionKind::SERVER, port, ipv6);
                        }};

  // `system.linux`, null if it could not be read, when the schema's defaults apply.
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> settingsWatcher_;
  Rules rules_;
};

// The pages of a file and its size, or why they could not be had.
SystemCallError pagesOf(const char *path, PagesetHandle &pages, uint64_t &size) {
  int descriptor = open(path, O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) {
    return (errno == ENOENT) ? SystemCallError::kNotFound : SystemCallError::kAccessDenied;
  }
  uint64_t offset = 0;
  auto error = base::fileOperations()->pages(descriptor, &pages, &offset, &size);
  close(descriptor);
  if (error) {
    return SystemCallError::kAccessDenied;
  }
  // A file whose pages do not start its pageset is one this does not map.
  if (offset) {
    (void)base::handleClose(pages);
    return SystemCallError::kInvalid;
  }
  return SystemCallError::kSuccess;
}

// Mixes the file at `path`, as its inode, length and time of its last change, into `into`, an
// FNV-1a hash. Not its volume's number, which may be another once the computer starts again.
uint64_t identify(const char *path, uint64_t into) {
  struct stat status = {};
  if (stat(path, &status) != 0) {
    return into;
  }
  uint64_t fields[] = {static_cast<uint64_t>(status.st_ino), static_cast<uint64_t>(status.st_size),
                       static_cast<uint64_t>(status.st_mtim.tv_sec),
                       static_cast<uint64_t>(status.st_mtim.tv_nsec)};
  const auto *bytes = reinterpret_cast<const uint8_t *>(fields);
  for (size_t index = 0; index < sizeof(fields); ++index) {
    into = (into ^ bytes[index]) * 0x100000001b3;
  }
  return into;
}

base::rpc::Handled Monitor::start(StartContext context) {
  auto results = context.results();
  if (started || ending) {
    results.setStatus(static_cast<int64_t>(SystemCallError::kExists));
    context.reply();
    co_return;
  }
  if (machines_.stoppingComputer()) {
    results.setStatus(static_cast<int64_t>(SystemCallError::kNotReady));
    context.reply();
    fail(SystemCallError::kNotReady);
    co_return;
  }

  PagesetHandle kernel, image;
  uint64_t kernelSize = 0, imageSize = 0;
  auto status = pagesOf(kLinuxKernel, kernel, kernelSize);
  if (status == SystemCallError::kSuccess) {
    status = pagesOf(kLinuxImage, image, imageSize);
  }
  GuestHandle guest;
  VmarHandle memory;
  if (status == SystemCallError::kSuccess) {
    status = base::guestCreate(base::systemHandle(), context.paramHandles.payer.handle(), &guest,
                               &memory);
  }
  if (status != SystemCallError::kSuccess) {
    (void)base::handleClose(kernel);
    (void)base::handleClose(image);
    if (status != SystemCallError::kNoCall) {
      base::logError("Linux could not start (%d).", static_cast<int>(status));
    }
    results.setStatus(static_cast<int64_t>(status));
    context.reply();
    fail(status);
    co_return;
  }

  auto processors = sysconf(_SC_NPROCESSORS_ONLN);
  auto pages = sysconf(_SC_PHYS_PAGES);
  auto most =
      std::max<uint64_t>(static_cast<uint64_t>(std::max<long>(pages, 0)) * 4096 / 2, kLeastMemory) &
      ~uint64_t{(2 << 20) - 1};
  auto bytes = std::min(most, kStartMemory);
  results.setStatus(static_cast<int64_t>(SystemCallError::kSuccess));
  context.handles.guest = base::OwnedHandle(guest);
  context.handles.memory = base::Vmar(memory);
  context.handles.kernel = base::Pageset(kernel);
  context.handles.image = base::Pageset(image);
  results.setKernelSize(kernelSize);
  results.setImageSize(imageSize);
  results.setProcessors(
      static_cast<uint32_t>(std::clamp<long>(processors, 1, static_cast<long>(kGuestMostVcpus))));
  results.setBytes(bytes);
  results.setMost(most);
  const char *user = getlogin();
  results.setUser((user && base::isUserName(user)) ? user : base::kDefaultUserName);
  auto shared = results.initFolders(static_cast<unsigned>(folders.size()));
  for (unsigned index = 0; index < shared.size(); ++index) {
    shared[index].setPath(folders[index].first.c_str());
    shared[index].setWrite(folders[index].second);
  }
  results.setLocal(local);
  results.setInternet(internet);
  results.setComponent(
      identify(kMonitorProgram, identify(kLinuxImage, identify(kLinuxKernel, 0xcbf29ce484222325))));
  context.reply();

  started = true;
  auto callers = std::move(waiting);
  waiting.clear();
  for (auto &caller : callers) {
    give(std::move(caller));
  }
  machines_.guestStarted();
  co_return;
}

void Monitor::give(rpc::Machines::Service::RunContext context) {
  base::ChannelPair pair;
  try {
    pair = base::Channel::create();
  } catch (const std::exception &) {
    context.results().setStatus(static_cast<int64_t>(SystemCallError::kNoMemory));
    context.reply();
    return;
  }
  pass(std::move(pair.first), ::SessionKind::COMMAND);
  context.results().setStatus(static_cast<int64_t>(SystemCallError::kSuccess));
  context.handles.session = std::move(pair.second);
  context.reply();
}

void Monitor::pass(base::Channel session, ::SessionKind kind, uint32_t port, bool ipv6) {
  if (asking_) {
    asking_->handles.session = std::move(session);
    asking_->results().setKind(kind);
    asking_->results().setPort(port);
    asking_->results().setIpv6(ipv6);
    asking_->reply();
    asking_.reset();
    ++given_;
  } else {
    queued_.push_back({std::move(session), kind, port, ipv6});
  }
}

void Monitor::fail(SystemCallError status) {
  machines_.failed(status);
  auto callers = std::move(waiting);
  waiting.clear();
  for (auto &caller : callers) {
    caller.results().setStatus(static_cast<int64_t>(status));
    caller.reply();
  }
  ending = true;
  machines_.retire(*this);
}

base::rpc::Handled Monitor::next(NextContext context) {
  if (!queued_.empty()) {
    auto &queued = queued_.front();
    context.handles.session = std::move(queued.session);
    context.results().setKind(queued.kind);
    context.results().setPort(queued.port);
    context.results().setIpv6(queued.ipv6);
    queued_.pop_front();
    ++given_;
    context.reply();
    co_return;
  }
  asking_.emplace(std::move(context));
  co_return;
}

base::rpc::Handled Monitor::stop(StopContext context) {
  // As the computer stops, what was queued for the guest is let go.
  bool granted = machines_.stoppingComputer() ||
                 ((context.params().getReceived() == given_) && queued_.empty() && waiting.empty());
  if (granted) {
    queued_.clear();
    ending = true;
    for (auto port : context.params().getPorts()) {
      ports.push_back(port);
    }
    machines_.keepPorts(ports);
    asking_.reset();
    machines_.retire(*this);
  }
  context.results().setGranted(granted);
  context.reply();
  co_return;
}

// Power's connection, which may also say the computer sleeps.
class PowerCaller final : public rpc::Machines::Service {
public:
  explicit PowerCaller(Machines &machines) : machines_(machines) {}

  base::rpc::Handled run(RunContext context) override { return machines_.run(std::move(context)); }
  base::rpc::Handled guests(GuestsContext context) override {
    return machines_.guests(std::move(context));
  }
  base::rpc::Handled sleeping(SleepingContext context) override {
    return machines_.sleep(std::move(context));
  }
  base::rpc::Handled stopping(StoppingContext context) override {
    return machines_.stop(std::move(context));
  }

private:
  Machines &machines_;
};

void Machines::connect(base::Channel channel, bool power) {
  std::erase_if(callers_, [](const std::unique_ptr<rpc::Machines::Server> &caller) {
    return caller->finished() && caller->idle();
  });
  rpc::Machines::Service *service = this;
  if (power) {
    powerCallers_.push_back(std::make_unique<PowerCaller>(*this));
    service = powerCallers_.back().get();
  }
  auto caller = std::make_unique<rpc::Machines::Server>(executor_, std::move(channel), *service);
  caller->start();
  callers_.push_back(std::move(caller));
}

base::rpc::Handled Machines::sleep(SleepingContext context) {
  auto sleeping = context.params().getSleeping();
  // Each client is held while it is asked, as its monitor may end and be forgotten meanwhile.
  std::vector<std::shared_ptr<base::rpc::Client>> asked;
  for (auto &monitor : monitors_) {
    if (monitor->started && !monitor->ending && monitor->guest && !monitor->guest->finished()) {
      asked.push_back(monitor->guest);
    }
  }
  for (auto &client : asked) {
    rpc::MachineGuest::Client guest(*client);
    auto request = guest.sleepRequest();
    request.setSleeping(sleeping);
    (void)co_await request.send();
  }
  context.reply();
  co_return;
}

base::rpc::Handled Machines::stop(StoppingContext context) {
  stopping_ = context.params().getStopping();
  changed_.notify();
  if (!stopping_) {
    context.reply();
    co_return;
  }
  // Each monitor saves its guest and ends, as one already saving its guest does. One that has not
  // started its guest ends at once.
  std::vector<std::shared_ptr<base::rpc::Client>> asked;
  for (auto &monitor : monitors_) {
    if (!monitor->ending && monitor->guest && !monitor->guest->finished()) {
      asked.push_back(monitor->guest);
    }
  }
  for (auto &client : asked) {
    rpc::MachineGuest::Client guest(*client);
    (void)co_await guest.saveRequest().send();
  }
  auto running = [this] {
    return std::ranges::any_of(
        monitors_, [](const auto &each) { return each->process.valid() && !each->exited; });
  };
  auto deadline = std::chrono::steady_clock::now() + kSavingWait;
  executor_.spawn(wake(kSavingWait));
  while (running() && (std::chrono::steady_clock::now() < deadline)) {
    co_await changed_;
  }
  if (running()) {
    base::logWarning("Linux was not saved within %lld seconds of the computer starting to stop.",
                     static_cast<long long>(kSavingWait.count()));
  }
  context.reply();
  co_return;
}

base::Async<bool> Machines::holdWhileStopping() {
  while (stopping_) {
    co_await changed_;
  }
  co_return true;
}

base::Task Machines::wake(std::chrono::nanoseconds after) {
  auto timer = base::Timer::create();
  timer.setAfter(after);
  co_await base::Awaitable(executor_, timer.handle());
  changed_.notify();
}

base::rpc::Handled Monitor::rules(RulesContext context) {
  const auto &rules = machines_.rules();
  if (context.params().getKnown() == rules.generation) {
    waitingForRules_.emplace(std::move(context));
    co_return;
  }
  auto results = context.results();
  results.setGeneration(rules.generation);
  results.setPause(rules.pause);
  results.setSave(rules.save);
  context.reply();
  co_return;
}

void Monitor::changed(const Rules &rules) {
  if (!waitingForRules_) {
    return;
  }
  auto results = waitingForRules_->results();
  results.setGeneration(rules.generation);
  results.setPause(rules.pause);
  results.setSave(rules.save);
  waitingForRules_->reply();
  waitingForRules_.reset();
}

const Rules &Machines::rules() {
  if (rules_.generation) {
    return rules_;
  }
  settings::Diagnostic error;
  settings_ = settings::domain::open({}, "system.linux", error);
  if (!settings_ || !error.message.empty()) {
    base::logWarning("The Linux settings could not be read: %s.", error.format().c_str());
  }
  if (settings_) {
    for (const auto *key : {"pauseAfter", "saveAfter"}) {
      settings_->subscribe(key, [this](std::string_view, const settings::Value *,
                                       const settings::Value *) { readRules(); });
    }
    settingsWatcher_ = std::make_unique<settings::Watcher>(
        executor_, *settings_, settings::Roots{}, "system.linux",
        [](const settings::Diagnostic &error) {
          base::logWarning("The Linux settings were not applied: %s.", error.format().c_str());
        });
  }
  readRules();
  return rules_;
}

// Reads the idle rules again, and tells each monitor waiting for them if they changed.
void Machines::readRules() {
  auto milliseconds = [&](const char *key, double unit, double fallback) {
    auto *value = settings_ ? settings_->get(key) : nullptr;
    auto amount = (value && value->isNumber()) ? value->asNumber() : fallback;
    return static_cast<uint64_t>(std::llround(std::max(amount, 0.0) * unit));
  };
  Rules read = {rules_.generation + 1, milliseconds("pauseAfter", 1000, 30),
                milliseconds("saveAfter", 60000, 5)};
  if (rules_.generation && (read.pause == rules_.pause) && (read.save == rules_.save)) {
    return;
  }
  rules_ = read;
  for (auto &monitor : monitors_) {
    monitor->changed(rules_);
  }
}

base::rpc::Handled Machines::run(RunContext context) {
  if (access(kLinuxKernel, F_OK) || access(kLinuxImage, F_OK)) {
    context.results().setStatus(static_cast<int64_t>(SystemCallError::kNotFound));
    context.reply();
    co_return;
  }
  (void)co_await holdWhileStopping();
  auto directory = resolve(context.params().getDirectory().cStr());
  if (co_await share(folderFor(directory))) {
    context.results().setDirectory(directory.c_str());
  }
  (void)co_await holdWhileStopping();
  if (current_ && current_->started) {
    current_->give(std::move(context));
    co_return;
  }
  if (current_) {
    current_->waiting.push_back(std::move(context));
    co_return;
  }

  auto *started = makeMonitor();
  started->waiting.push_back(std::move(context));
  (void)co_await begin(started);
  co_return;
}

Monitor *Machines::makeMonitor() {
  // The guest resumes in it, and listens again where it did.
  servers_.close();
  auto monitor = std::make_unique<Monitor>(*this);
  auto *made = monitor.get();
  monitors_.push_back(std::move(monitor));
  current_ = made;
  return made;
}

// Launches a monitor makeMonitor() made. If it cannot be, what waits for its guest is answered, and
// it is forgotten.
base::Async<bool> Machines::begin(Monitor *started) {
  // A monitor that has agreed to end may still be saving the guest, which this one resumes.
  while (std::ranges::any_of(monitors_, [&](const auto &each) {
    return (each.get() != started) && each->ending && !each->exited;
  })) {
    co_await changed_;
  }
  auto status = co_await launch(*started);
  if (status != SystemCallError::kSuccess) {
    base::logError("The monitor could not be started (%d).", static_cast<int>(status));
    started->fail(SystemCallError::kUnexpected);
    std::erase_if(monitors_, [started](const auto &each) { return each.get() == started; });
    launched_.notify();
    co_return false;
  }
  launched_.notify();
  executor_.spawn(watch(started));
  co_return true;
}

base::Async<std::shared_ptr<FilesLink>> Machines::openFiles(bool start) {
  if (access(kLinuxKernel, F_OK) || access(kLinuxImage, F_OK) || (stopping_ && !start)) {
    co_return nullptr;
  }
  (void)co_await holdWhileStopping();
  // Twice, for a guest that was stopping as it was asked.
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (!current_) {
      if (!start || !co_await begin(makeMonitor())) {
        co_return nullptr;
      }
    }
    auto *monitor = current_;
    if (!monitor || (!start && !monitor->started)) {
      co_return nullptr;
    }
    while (held(monitor) && !monitor->started && !monitor->ending) {
      co_await changed_;
    }
    if (!held(monitor) || monitor->ending) {
      continue;
    }
    base::ChannelPair pair;
    try {
      pair = base::Channel::create();
    } catch (const std::exception &) {
      co_return nullptr;
    }
    monitor->pass(std::move(pair.first), ::SessionKind::FILES);
    auto link = std::make_shared<FilesLink>(executor_, std::move(pair.second));
    link->start();
    co_return link;
  }
  co_return nullptr;
}

void Machines::docker(base::Channel client) {
  auto relay = std::make_shared<DockerRelay>(
      executor_, std::move(client), [this] { return openSession(::SessionKind::DOCKER); },
      [this](std::string path) { return shareBound(std::move(path)); });
  relay->start();
}

// While no guest runs, the person is asked about the network first, as for a command.
base::Async<std::pair<SystemCallError, base::Channel>>
Machines::openSession(::SessionKind kind, uint32_t port, bool ipv6) {
  if (access(kLinuxKernel, F_OK) || access(kLinuxImage, F_OK)) {
    co_return std::pair{SystemCallError::kNotFound, base::Channel()};
  }
  (void)co_await holdWhileStopping();
  if (!current_) {
    (void)co_await share({});
  }
  (void)co_await holdWhileStopping();
  // Twice, for a guest that was stopping as it was asked.
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto failures = failures_;
    if (!current_ && !co_await begin(makeMonitor())) {
      co_return std::pair{SystemCallError::kUnexpected, base::Channel()};
    }
    auto *monitor = current_;
    while (monitor && held(monitor) && !monitor->started && !monitor->ending) {
      co_await changed_;
    }
    if (!monitor || !held(monitor) || monitor->ending) {
      if (failures_ != failures) {
        co_return std::pair{failure_, base::Channel()};
      }
      continue;
    }
    base::ChannelPair pair;
    try {
      pair = base::Channel::create();
    } catch (const std::exception &) {
      co_return std::pair{SystemCallError::kNoMemory, base::Channel()};
    }
    monitor->pass(std::move(pair.first), kind, port, ipv6);
    co_return std::pair{SystemCallError::kSuccess, std::move(pair.second)};
  }
  co_return std::pair{SystemCallError::kUnexpected, base::Channel()};
}

// Shares the folder holding `path`, which a container or volume binds and names the host's, as a
// command's folder is shared: the folder the nearest directory there that exists is in, since the
// engine makes the rest in Linux. See services/machines.md#docker.
base::Async<bool> Machines::shareBound(std::string path) {
  // Docker cleans the path, so "." and ".." are taken as it would take them.
  std::vector<std::string_view> kept;
  for (auto part : filesystem::view::components(path)) {
    if (part == "..") {
      if (!kept.empty()) {
        kept.pop_back();
      }
    } else if (part != ".") {
      kept.push_back(part);
    }
  }
  std::string directory;
  for (auto part : kept) {
    directory += '/';
    directory += part;
  }
  // A path under /Home resolves through the host's link to /User/Home, which Linux has too.
  for (;;) {
    struct stat status = {};
    if (directory.empty() || (stat(directory.c_str(), &status) == 0 && S_ISDIR(status.st_mode))) {
      break;
    }
    directory.resize(directory.rfind('/'));
  }
  co_return co_await share(folderFor(resolve(directory.empty() ? "/" : directory)));
}

void Machines::guestStarted() {
  changed_.notify();
  if (format_) {
    format_->guestStarted();
  }
  executor_.spawn(attach());
}

// What Linux's disk has room to grow into, which the volume's space gives while no guest runs: the
// room on the volume it is on, as far as the disk's length.
bool room(filesystem::Space &into) {
  struct statvfs volume = {};
  if (statvfs(kLinuxState, &volume) != 0) {
    return false;
  }
  into.blockSize = volume.f_frsize ? volume.f_frsize : volume.f_bsize;
  if (!into.blockSize) {
    return false;
  }
  into.totalBlocks = kDiskSize / into.blockSize;
  into.freeBlocks = std::min<uint64_t>(volume.f_bavail, into.totalBlocks);
  return true;
}

base::Task Machines::attach() {
  if (attached_ || attaching_) {
    co_return;
  }
  attaching_ = true;
  struct Attaching {
    bool &flag;
    ~Attaching() { flag = false; }
  } attaching{attaching_};

  // Kept from the first try on, since the namespace asks this service about the source as it
  // attaches it.
  if (!home_) {
    auto connect = [this](bool start) { return openFiles(start); };
    auto made = std::make_unique<HomeFormat>(executor_, std::move(connect), room);
    auto *format = made.get();
    auto volume = std::make_unique<filesystem::Volume>(
        executor_, std::move(made), std::make_unique<filesystem::Reader>(executor_));
    if (!co_await volume->mount()) {
      base::logError("The volume of Linux's files could not be made.");
      co_return;
    }
    home_ = std::move(volume);
    format_ = format;
  }
  auto opened = co_await base::openService(executor_, "vfs");
  if (!opened.ok()) {
    base::logError("The volume of Linux's files could not be mounted (%d).",
                   static_cast<int>(opened.status()));
    co_return;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Vfs::kInterfaceId);
  transport.start();
  rpc::Vfs::Client vfs(transport);
  auto request = vfs.attachRequest();
  request.setService(kFileSystemService);
  request.setSource(kHomeSource);
  request.setQualifier("");
  auto answered = co_await request.send();
  transport.stop();
  if (!answered.ok()) {
    base::logError("The volume of Linux's files could not be mounted (%d).",
                   static_cast<int>(answered.status()));
    co_return;
  }
  attached_ = true;
  base::logInfo("Linux's files are at %s.", answered.results().getTarget().cStr());
}

base::rpc::Handled Machines::guests(GuestsContext context) {
  // Asked one at a time: there is seldom more than one. Each client is held while it is asked, as
  // its monitor may end and be forgotten meanwhile.
  std::vector<std::pair<uint64_t, std::shared_ptr<base::rpc::Client>>> asked;
  for (auto &monitor : monitors_) {
    if (monitor->started && !monitor->ending && monitor->guest && !monitor->guest->finished()) {
      asked.emplace_back(monitor->process.id(), monitor->guest);
    }
  }
  std::vector<std::pair<uint64_t, std::unique_ptr<capnp::MallocMessageBuilder>>> answers;
  auto processes = context.params().getProcesses();
  for (auto &[identity, client] : asked) {
    rpc::MachineGuest::Client guest(*client);
    auto request = guest.statusRequest();
    request.setProcesses(processes);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      continue;
    }
    auto kept = std::make_unique<capnp::MallocMessageBuilder>();
    kept->setRoot(answer.results().getGuest());
    answers.emplace_back(identity, std::move(kept));
  }
  auto list = context.results().initGuests(static_cast<unsigned>(answers.size()));
  for (unsigned i = 0; i < answers.size(); i++) {
    list.setWithCaveats(i, answers[i].second->getRoot<::GuestInfo>().asReader());
    list[i].setProcess(answers[i].first);
  }
  context.reply();
  co_return;
}

base::Async<SystemCallError> Machines::launch(Monitor &monitor) {
  if (!loader_ || loader_->finished()) {
    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok()) {
      co_return opened.status();
    }
    loader_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                  rpc::Loader::kInterfaceId);
    loader_->start();
  }
  base::ChannelPair pair, status;
  try {
    pair = base::Channel::create();
    status = base::Channel::create();
  } catch (const std::exception &) {
    co_return SystemCallError::kNoMemory;
  }
  // The log, the channels, what Linux keeps, the folders shared with it, the network it may reach
  // and listeners for its servers: no other files and no other services. Without the user volume
  // there is nothing to keep, and the guest starts without its disk.
  auto state = ((mkdir("/User/State", 0755) == 0) || (errno == EEXIST)) &&
               ((mkdir(kLinuxState, 0700) == 0) || (errno == EEXIST));
  if (!state) {
    base::logWarning("Linux will keep nothing: %s could not be made (%s).", kLinuxState,
                     strerror(errno));
  }
  auto kept = co_await approved();
  monitor.folders = std::move(kept.folders);
  monitor.local = kept.local;
  monitor.internet = kept.internet;
  auto granted = static_cast<unsigned>(monitor.folders.size()) + (state ? 1 : 0);

  rpc::Loader::Client loader(*loader_);
  auto launch = loader.launchRequest();
  launch.setName(kMonitorProgram);
  launch.initArguments(1).set(0, "Monitor");
  // Asked to end as the machine stops, which nothing else would ask of it.
  launch.setBackground(true);
  auto restriction = launch.initRestriction();
  std::vector<const char *> given = {"logger", "vfs", "network:guests"};
  if (monitor.local) {
    given.push_back("network:local");
  }
  if (monitor.internet) {
    given.push_back("network:internet");
  }
  auto uses = restriction.initUses(static_cast<unsigned>(given.size()));
  for (unsigned index = 0; index < uses.size(); ++index) {
    uses.set(index, given[index]);
  }
  restriction.setView(true);
  auto files = restriction.initFiles(granted);
  unsigned index = 0;
  if (state) {
    files[index].setPath(kLinuxState);
    files[index++].setWrite(true);
  }
  for (const auto &[path, write] : monitor.folders) {
    files[index].setPath(path.c_str());
    files[index++].setWrite(write);
  }
  auto ids = launch.initHandleIds(2);
  ids.set(0, kHostStartupHandle);
  ids.set(1, kGuestStartupHandle);
  launch.handles.handles.emplace_back(
      base::OwnedHandle(Handle(static_cast<uint64_t>(pair.second.release()))));
  launch.handles.handles.emplace_back(
      base::OwnedHandle(Handle(static_cast<uint64_t>(status.second.release()))));
  auto launched = co_await launch.send();
  if (!launched.ok()) {
    co_return launched.status();
  }
  monitor.process = launched.handles.process.take();
  monitor.session = launched.results().getSession();
  monitor.server =
      std::make_unique<rpc::MachineHost::Server>(executor_, std::move(pair.first), monitor);
  monitor.server->start();
  monitor.guest = std::make_shared<base::rpc::Client>(executor_, std::move(status.first),
                                                      rpc::MachineGuest::kInterfaceId);
  monitor.guest->start();
  co_return SystemCallError::kSuccess;
}

// What is kept for Linux that it can be given: the folders a view may hold that are directories,
// and the network. Nothing if the Policy service cannot say.
base::Async<Machines::Access> Machines::approved() {
  Access found;
  auto opened = co_await base::openService(executor_, "policy");
  if (!opened.ok()) {
    base::logWarning("What Linux may use could not be read (%d).",
                     static_cast<int>(opened.status()));
    co_return found;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Policy::kInterfaceId);
  transport.start();
  rpc::Policy::Client policy(transport);
  auto answer = co_await policy.guestAccessRequest().send();
  if (answer.ok()) {
    auto results = answer.results();
    for (auto folder : results.getFolders()) {
      std::string path = folder.getPath().cStr();
      struct stat status = {};
      if (filesystem::view::checkPath(path) && !filesystem::view::withheld(path) &&
          (stat(path.c_str(), &status) == 0) && S_ISDIR(status.st_mode)) {
        found.folders.emplace_back(filesystem::view::normal(path), folder.getWrite());
      }
    }
    found.local = results.getLocal();
    found.internet = results.getInternet();
  } else {
    base::logWarning("What Linux may use could not be read (%d).",
                     static_cast<int>(answer.status()));
  }
  transport.stop();
  co_return found;
}

// Shares `folder`, empty for none, with Linux where the person allows it, before a command runs
// there, and says whether it is shared. When no guest is running, the person is asked about the
// network too, until it is answered. A guest starting reads what is approved as it starts; a
// running one's monitor is given whatever folders are approved that it does not see, and told
// them. See services/machines.md#shared-folders.
base::Async<bool> Machines::share(std::string folder) {
  // A running guest keeps the network it started with.
  auto network = !current_;
  if (folder.empty() && !network) {
    co_return false;
  }
  if (current_ && current_->session && holdsPath(current_->folders, folder)) {
    co_return true;
  }
  auto opened = co_await base::openService(executor_, "policy");
  if (!opened.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Policy::kInterfaceId);
  transport.start();
  rpc::Policy::Client policy(transport);
  auto request = policy.shareFolderRequest();
  request.setPath(folder.c_str());
  request.setNetwork(network);
  auto answer = co_await request.send();
  transport.stop();
  if (!answer.ok() || !answer.results().getShared()) {
    if (!answer.ok() && (answer.status() != SystemCallError::kNoCall)) {
      base::logWarning("Whether Linux may use %s could not be asked (%d).",
                       folder.empty() ? "the network" : folder.c_str(),
                       static_cast<int>(answer.status()));
    }
    co_return false;
  }

  // A monitor launching may have read the folders before this one was approved.
  while (current_ && !current_->ending && !current_->session) {
    co_await launched_;
  }
  auto *monitor = current_;
  if (!monitor || monitor->ending || holdsPath(monitor->folders, folder)) {
    co_return true;
  }
  auto folders = (co_await approved()).folders;
  if (!held(monitor) || monitor->ending) {
    co_return true;
  }
  // Folders taken away meanwhile stay, as the monitor's view keeps them until it ends.
  std::vector<std::pair<std::string, bool>> added;
  for (const auto &each : folders) {
    if (!holdsPath(monitor->folders, each.first)) {
      added.push_back(each);
    }
  }
  if (!added.empty()) {
    rpc::Loader::Client loader(*loader_);
    auto widen = loader.shareRequest();
    widen.setSession(monitor->session);
    auto paths = widen.initPaths(static_cast<unsigned>(added.size()));
    for (unsigned index = 0; index < paths.size(); ++index) {
      paths.set(index, added[index].first.c_str());
    }
    auto widened = co_await widen.send();
    if (!widened.ok()) {
      base::logWarning("The monitor could not be given %s (%d).", folder.c_str(),
                       static_cast<int>(widened.status()));
      co_return false;
    }
    if (!held(monitor) || monitor->ending) {
      co_return true;
    }
  }
  monitor->folders.insert(monitor->folders.end(), added.begin(), added.end());
  const auto &shared = monitor->folders;
  auto guest = monitor->guest;
  rpc::MachineGuest::Client client(*guest);
  auto told = client.shareRequest();
  auto list = told.initFolders(static_cast<unsigned>(shared.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    list[index].setPath(shared[index].first.c_str());
    list[index].setWrite(shared[index].second);
  }
  co_return (co_await told.send()).ok();
}

void Machines::keepPorts(const std::vector<uint32_t> &ports) {
  if (ports.empty()) {
    (void)unlink(kGuestPorts);
    return;
  }
  std::string text;
  for (auto port : ports) {
    text += std::to_string(port) + "\n";
  }
  auto temporary = std::string(kGuestPorts) + ".new";
  auto *file = fopen(temporary.c_str(), "w");
  auto written = file && (fwrite(text.data(), 1, text.size(), file) == text.size());
  if (file) {
    written = (fclose(file) == 0) && written;
  }
  if (!written || (rename(temporary.c_str(), kGuestPorts) != 0)) {
    base::logWarning("The ports of Linux's servers could not be kept: %s.", strerror(errno));
    (void)unlink(temporary.c_str());
  }
}

void Machines::listenSaved() {
  if (access(kGuestState, F_OK) != 0) {
    return;
  }
  auto *file = fopen(kGuestPorts, "r");
  if (!file) {
    return;
  }
  std::vector<uint32_t> ports;
  unsigned port = 0;
  while (fscanf(file, "%u", &port) == 1) {
    if (port && (port <= 65535)) {
      ports.push_back(port);
    }
  }
  fclose(file);
  if (!ports.empty() && !current_) {
    servers_.listen(ports);
  }
}

base::Task Machines::watch(Monitor *monitor) {
  (void)co_await base::Awaitable(executor_, monitor->process.handle());
  if (!monitor->started) {
    monitor->fail(SystemCallError::kUnexpected);
  }
  monitor->exited = true;
  // A guest saved as it ended still answers at its servers' ports.
  if (!monitor->ports.empty() && !current_ && (access(kGuestState, F_OK) == 0)) {
    servers_.listen(monitor->ports);
  }
  retire(*monitor);
  monitor->ending = true;
  if (monitor->server) {
    monitor->server->close();
  }
  // Kept until its server has nothing left to answer.
  std::erase_if(monitors_, [](const std::unique_ptr<Monitor> &each) {
    return each->ending && (!each->server || (each->server->finished() && each->server->idle()));
  });
}

// What the namespace mounts the volume of Linux's files through.
class FileSystemService final : public rpc::FileSystem::Service {
public:
  explicit FileSystemService(Machines &machines) : machines_(machines) {}

  base::rpc::Handled probe(ProbeContext context) override {
    auto *volume = found(context.params().getSource().cStr());
    context.results().setRecognised(volume != nullptr);
    if (volume) {
      context.results().setLabel(volume->label().c_str());
      context.results().setIdentifier(volume->identifier().c_str());
      context.results().setFormat("linux");
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled mount(MountContext context) override {
    auto *volume = found(context.params().getSource().cStr());
    if (!volume) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (context.params().getReadOnly()) {
      volume->restrict();
    }
    context.results().setLabel(volume->label().c_str());
    context.results().setIdentifier(volume->identifier().c_str());
    context.results().setReadOnly(volume->readOnly());
    context.results().setFormat("linux");
    context.handles.root = base::Channel(volume->serveRoot());
    context.reply();
    co_return;
  }

  base::rpc::Handled space(SpaceContext context) override {
    auto *volume = found(context.params().getSource().cStr());
    filesystem::Space room;
    if (!volume) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!co_await volume->space(room)) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    context.results().setBlockSize(room.blockSize);
    context.results().setTotalBlocks(room.totalBlocks);
    context.results().setFreeBlocks(room.freeBlocks);
    context.reply();
    co_return;
  }

  base::rpc::Handled flush(FlushContext context) override {
    auto *volume = found(context.params().getSource().cStr());
    if (!volume) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!co_await volume->flush()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled unmount(UnmountContext context) override {
    if (!found(context.params().getSource().cStr())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled snapshots(SnapshotsContext context) override {
    context.results().initSnapshots(0);
    context.reply();
    co_return;
  }

  base::rpc::Handled snapshot(SnapshotContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  base::rpc::Handled forget(ForgetContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

private:
  filesystem::Volume *found(std::string_view source) const {
    return (source == kHomeSource) ? machines_.home() : nullptr;
  }

  Machines &machines_;
};

// Answers the Loader's Provider.connect for its services: a Machines channel for `machines`, the
// namespace's FileSystem channel for filesystem.linux, and a connection to Docker's socket for
// machines.docker.
class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, Machines &machines)
      : executor_(executor), machines_(machines), files_(machines) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::string_view service = context.params().getService().cStr();
    if (service == kFileSystemService) {
      auto server = std::make_unique<rpc::FileSystem::Server>(
          executor_, context.paramHandles.client.take(), files_);
      server->start();
      fileSystems_.push_back(std::move(server));
    } else if (service == kDockerService) {
      machines_.docker(context.paramHandles.client.take());
    } else {
      auto power = false;
      for (auto scope : context.params().getScopes()) {
        power = power || (std::string_view(scope.cStr()) == kPowerScope);
      }
      machines_.connect(context.paramHandles.client.take(), power);
    }
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Machines &machines_;
  FileSystemService files_;
  std::vector<std::unique_ptr<rpc::FileSystem::Server>> fileSystems_;
};
} // namespace
} // namespace desktop::machines::service

int main(int, char *[], char *[]) {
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
  try {
    desktop::machines::service::Machines machines(executor);
    desktop::machines::service::Provider provided(executor, machines);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();
    // Started at boot to mount Linux's files once Linux has kept some: its disk is made as it
    // first starts.
    if (!access(desktop::machines::kLinuxKernel, F_OK) &&
        !access(desktop::machines::kLinuxDisk, F_OK)) {
      executor.spawn(machines.attach());
    }
    if (!access(desktop::machines::kLinuxKernel, F_OK)) {
      machines.listenSaved();
    }
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The Machines service stopped: %s.", thrown.what());
    return 1;
  }
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

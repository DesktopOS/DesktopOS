/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   VmManager
 *   Desktop VM Manager
 **********************************************************/
#include "vmmanager.h"
#include "agent.h"
#include "docker.h"
#include "servers.h"
#include "volume.h"
#include <algorithm>
#include <applications/types.h>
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
#include <thread>
#include <type_traits>
#include <unistd.h>
#include <vector>
#include <vfs.rpc.h>
#include <vms.rpc.h>
#include <window.rpc.h>

// Starts the Linux guest's worker when a command is asked for, and gives it the guest, the files
// to start, and each command's session; opens Linux's applications for the Open service; serves the
// Linux user's home directory as a volume; and relays programs' connections to Docker's socket to
// the engine in Linux. Each starts the guest too. See services/vms.md.
namespace desktop::vms::manager {
namespace {

// The name the namespace reaches the volume of Linux's files by, and its source there.
constexpr char kFileSystemService[] = "filesystem.linux";
constexpr char kHomeSource[] = "linux";

// The name programs reach Docker's engine by, which /dev/docker opens
// (services/local-sockets.md#service-sockets).
constexpr char kDockerService[] = "vms.docker";

// The scope Power opens the service with (`vms:power`), which may say the computer sleeps or
// stops.
constexpr std::string_view kPowerScope = "power";

// The scope the Open service opens the service with (`vms:open`), which may open Linux's
// applications.
constexpr std::string_view kOpenScope = "open";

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
// services/vms.md#shared-folders.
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

// What a person names for Linux: a file or folder of the host's where it resolves, links and all,
// or one of Linux's own home directory, as the agent takes it (services/vms/agent.md). Empty if it
// is not there.
struct Place {
  std::string path;
  // The folder to share for it, empty for none.
  std::string share;
  bool linux = false;
};

// Finds `path`, with Linux's home directory at `home` on the host, empty where it is not. A folder
// is shared itself, or the work tree it is in, and a file with the folder holding it.
Place findPlace(const std::string &path, const std::string &home) {
  Place found;
  found.path = resolve(path);
  if (found.path.empty()) {
    return found;
  }
  if (!home.empty() && filesystem::view::holds(home, found.path)) {
    found.path = "~" + found.path.substr(home.size());
    found.linux = true;
    return found;
  }
  struct stat status = {};
  auto folder = (stat(found.path.c_str(), &status) == 0) && S_ISDIR(status.st_mode);
  found.share = folderFor(folder ? found.path : found.path.substr(0, found.path.rfind('/')));
  return found;
}

// Whether one of `folders` holds `path`.
bool holdsPath(const std::vector<std::pair<std::string, bool>> &folders, const std::string &path) {
  return std::ranges::any_of(
      folders, [&](const auto &folder) { return filesystem::view::holds(folder.first, path); });
}

class VmManager;

// How long the guest goes unused before it is paused and before it is saved, in milliseconds, 0 for
// never, as `system.linux` has them; whether the color scheme is a dark one; the time zone's name;
// and how many times they have changed.
struct Rules {
  uint64_t generation = 0;
  uint64_t pause = 0;
  uint64_t save = 0;
  bool dark = false;
  std::string zone;
};

// A worker, from its start until it ends, and the sessions given to it.
class Worker final : public rpc::VmHost::Service {
public:
  explicit Worker(VmManager &manager) : manager_(manager) {}

  base::rpc::Handled start(StartContext context) override;
  base::rpc::Handled next(NextContext context) override;
  base::rpc::Handled stop(StopContext context) override;
  base::rpc::Handled rules(RulesContext context) override;
  base::rpc::Handled forward(ForwardContext context) override;

  // Answers the worker's wait for the rules to change.
  void changed(const Rules &rules);

  // Gives the worker a new session, and answers its caller with the other end.
  void give(rpc::VmManager::Service::RunContext context);

  // Gives the worker a session's channel, of `kind`; for a server's connection, the port it was
  // made to and whether over IPv6.
  void pass(base::Channel session, ::SessionKind kind, uint32_t port = 0, bool ipv6 = false);

  // Answers callers waiting for the guest with `status`.
  void fail(SystemCallError status);

  std::unique_ptr<rpc::VmHost::Server> server;
  base::Process process;
  // The session its launch answered with, once launched, by which its view is widened.
  uint64_t session = 0;
  // The worker's own server, which says what the guest is doing.
  std::shared_ptr<base::rpc::Client> guest;

  // The folders shared with Linux, which the worker's view holds, and whether each may be
  // changed.
  std::vector<std::pair<std::string, bool>> folders;

  // Where Linux's home directory is on the host, which the worker's view holds, or empty.
  std::string home;

  // Whether Linux may reach the local network and the internet, which the worker was given.
  bool local = false;
  bool internet = false;

  // The guest has been made; until then callers wait.
  bool started = false;
  std::vector<rpc::VmManager::Service::RunContext> waiting;

  // Whether the worker has agreed to end, after which it is given nothing, and whether it has.
  bool ending = false;
  bool exited = false;

  // The ports Linux's servers listened on as the worker agreed to end.
  std::vector<uint32_t> ports;

private:
  VmManager &manager_;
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

// What a program may ask of the service beyond running commands: what Power and the Open service
// do.
struct Allowed {
  bool power = false;
  bool open = false;
};

// A program's connection to the service.
class Caller final : public rpc::VmManager::Service {
public:
  Caller(VmManager &manager, base::Executor &executor, base::Channel channel, Allowed allowed,
         std::vector<uint64_t> launchers)
      : manager_(manager), allowed_(allowed), launchers_(std::move(launchers)),
        server_(executor, std::move(channel), *this) {
    server_.start();
  }

  base::rpc::Handled run(RunContext context) override;
  base::rpc::Handled guests(GuestsContext context) override;
  base::rpc::Handled sleeping(SleepingContext context) override;
  base::rpc::Handled stopping(StoppingContext context) override;
  base::rpc::Handled open(OpenContext context) override;

  // Whether the program has gone, or runs a command in Linux; and the sessions of those that
  // launched it, as Provider.connect gives them.
  bool finished() { return server_.finished() && server_.idle(); }
  bool running() { return ran_ && !server_.finished(); }
  const std::vector<uint64_t> &launchers() const { return launchers_; }

private:
  VmManager &manager_;
  Allowed allowed_;
  bool ran_ = false;
  std::vector<uint64_t> launchers_;
  rpc::VmManager::Server server_;
};

class VmManager final {
public:
  using Service = rpc::VmManager::Service;

  explicit VmManager(base::Executor &executor) : executor_(executor) {}

  // The rules, followed from the first asked for on.
  const Rules &rules();

  // What a caller asks.
  base::rpc::Handled run(Service::RunContext context);
  base::rpc::Handled guests(Service::GuestsContext context);
  base::rpc::Handled open(Service::OpenContext context);

  // Pauses each guest as the computer is about to sleep, or resumes each, one at a time.
  base::rpc::Handled sleep(Service::SleepingContext context);

  // Saves each guest as the computer is about to stop, and holds what would start one or give it a
  // session until told the computer goes on.
  base::rpc::Handled stop(Service::StoppingContext context);
  bool stoppingComputer() const { return stopping_; }

  // Serves a caller, which may do what `allowed` says.
  void connect(base::Channel channel, Allowed allowed, std::vector<uint64_t> launchers);

  // Lets `worker` bring a window forward, where a person is using a program that launched one
  // running a command in Linux, and says whether it may.
  base::Async<bool> forward(uint64_t worker);

  // A worker's guest could not be had, for `status`, as VmManager.run says.
  void failed(SystemCallError status) {
    failure_ = status;
    ++failures_;
  }

  // The worker that is no longer the one to give sessions to.
  void retire(Worker &worker) {
    if (current_ == &worker) {
      current_ = nullptr;
    }
    changed_.notify();
  }

  // A worker has its guest: the volume of Linux's files is there from now on, and what waits for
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
  // none, as VmManager.run says; for a server's connection, the port it was made to and whether
  // over IPv6.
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

  base::Async<SystemCallError> launch(Worker &worker);
  base::Async<bool> activate(uint64_t worker, std::vector<uint64_t> askers);
  base::Async<SystemCallError> startApplication(base::Channel session,
                                                std::vector<std::string> arguments);
  Worker *makeWorker();
  base::Async<bool> begin(Worker *started);
  base::Async<Access> approved();
  base::Async<bool> share(std::string folder);
  base::Async<bool> shareBound(std::string path);

  // Does `work` on a thread of its own and answers with what it returns. What reads files a person
  // names is done so: they may be Linux's, which this service serves.
  template <typename Work> base::Async<std::invoke_result_t<Work>> apart(Work work) {
    struct Done {
      explicit Done(base::Executor &executor) : changed(executor) {}
      base::Waiters changed;
      std::optional<std::invoke_result_t<Work>> result;
    };
    auto done = std::make_shared<Done>(executor_);
    std::thread([this, done, work = std::move(work)]() mutable {
      executor_.post([done, result = work()] {
        done->result = result;
        done->changed.notify();
      });
    }).detach();
    while (!done->result) {
      co_await done->changed;
    }
    co_return std::move(*done->result);
  }
  base::Async<Place> find(std::string path) {
    return apart([path = std::move(path), home = homePath_] { return findPlace(path, home); });
  }

  bool held(Worker *worker) const {
    return std::ranges::any_of(workers_, [&](const auto &each) { return each.get() == worker; });
  }
  base::Task watch(Worker *worker);
  void readRules();

  base::Executor &executor_;
  std::unique_ptr<base::rpc::Client> loader_;
  std::unique_ptr<base::rpc::Client> compositor_;
  std::vector<std::unique_ptr<Caller>> callers_;
  std::vector<std::unique_ptr<Worker>> workers_;
  Worker *current_ = nullptr;

  // Notified as each launch ends, which a folder shared meanwhile waits for; and as a worker has
  // its guest or no longer gives sessions.
  base::Waiters launched_{executor_};
  base::Waiters changed_{executor_};

  // Why a guest last could not be had, and how many times one could not.
  SystemCallError failure_ = SystemCallError::kSuccess;
  uint64_t failures_ = 0;

  // Whether the computer is about to stop, from VmManager.stopping, until which what would start a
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
  // Where the namespace mounted it, empty until it has.
  std::string homePath_;

  // Where a saved guest's servers listened.
  SavedServers servers_{executor_, [this](uint32_t port, bool ipv6) {
                          return openSession(::SessionKind::SERVER, port, ipv6);
                        }};

  // `system.linux`, null if it could not be read, when the schema's defaults apply.
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> settingsWatcher_;
  // `system.appearance`, likewise, whose scheme is light.
  std::unique_ptr<settings::Store> appearance_;
  std::unique_ptr<settings::Watcher> appearanceWatcher_;
  std::unique_ptr<settings::Store> time_;
  std::unique_ptr<settings::Watcher> timeWatcher_;
  Rules rules_;
};

// Whether the color scheme `appearance`, `system.appearance`, names has a dark window color. One
// that sets none has the light one of the built-in colors.
bool isDark(const settings::Store *appearance) {
  const auto *name = appearance ? appearance->get("scheme") : nullptr;
  const auto *schemes = appearance ? appearance->get("schemes") : nullptr;
  const auto *scheme = (name && name->isString() && schemes && schemes->isObject())
                           ? schemes->find(name->asString())
                           : nullptr;
  const auto *window = (scheme && scheme->isObject()) ? scheme->find("window") : nullptr;
  unsigned red = 0, green = 0, blue = 0;
  if (!window || !window->isString() ||
      (sscanf(window->asString().c_str(), "#%2x%2x%2x", &red, &green, &blue) != 3)) {
    return false;
  }
  return red * 299 + green * 587 + blue * 114 < 128 * 1000;
}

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

base::rpc::Handled Worker::start(StartContext context) {
  auto results = context.results();
  if (started || ending) {
    results.setStatus(static_cast<int64_t>(SystemCallError::kExists));
    context.reply();
    co_return;
  }
  if (manager_.stoppingComputer()) {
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
  results.setHome(home.c_str());
  results.setLocal(local);
  results.setInternet(internet);
  results.setComponent(
      identify(kWorkerProgram, identify(kLinuxImage, identify(kLinuxKernel, 0xcbf29ce484222325))));
  context.reply();

  started = true;
  auto callers = std::move(waiting);
  waiting.clear();
  for (auto &caller : callers) {
    give(std::move(caller));
  }
  manager_.guestStarted();
  co_return;
}

void Worker::give(rpc::VmManager::Service::RunContext context) {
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

void Worker::pass(base::Channel session, ::SessionKind kind, uint32_t port, bool ipv6) {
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

void Worker::fail(SystemCallError status) {
  manager_.failed(status);
  auto callers = std::move(waiting);
  waiting.clear();
  for (auto &caller : callers) {
    caller.results().setStatus(static_cast<int64_t>(status));
    caller.reply();
  }
  ending = true;
  manager_.retire(*this);
}

base::rpc::Handled Worker::next(NextContext context) {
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

base::rpc::Handled Worker::stop(StopContext context) {
  // As the computer stops, what was queued for the guest is let go.
  bool granted = manager_.stoppingComputer() ||
                 ((context.params().getReceived() == given_) && queued_.empty() && waiting.empty());
  if (granted) {
    queued_.clear();
    ending = true;
    for (auto port : context.params().getPorts()) {
      ports.push_back(port);
    }
    manager_.keepPorts(ports);
    asking_.reset();
    manager_.retire(*this);
  }
  context.results().setGranted(granted);
  context.reply();
  co_return;
}

base::rpc::Handled Caller::run(RunContext context) {
  ran_ = true;
  return manager_.run(std::move(context));
}

base::rpc::Handled Caller::guests(GuestsContext context) {
  return manager_.guests(std::move(context));
}

base::rpc::Handled Caller::open(OpenContext context) {
  if (!allowed_.open) {
    context.fail(SystemCallError::kAccessDenied);
    return {};
  }
  return manager_.open(std::move(context));
}

base::rpc::Handled Caller::sleeping(SleepingContext context) {
  if (!allowed_.power) {
    context.fail(SystemCallError::kAccessDenied);
    return {};
  }
  return manager_.sleep(std::move(context));
}

base::rpc::Handled Caller::stopping(StoppingContext context) {
  if (!allowed_.power) {
    context.fail(SystemCallError::kAccessDenied);
    return {};
  }
  return manager_.stop(std::move(context));
}

void VmManager::connect(base::Channel channel, Allowed allowed, std::vector<uint64_t> launchers) {
  std::erase_if(callers_, [](const std::unique_ptr<Caller> &caller) { return caller->finished(); });
  callers_.push_back(std::make_unique<Caller>(*this, executor_, std::move(channel), allowed,
                                              std::move(launchers)));
}

base::Async<bool> VmManager::forward(uint64_t worker) {
  // The nearest first, as the terminal a command was typed in launched the shell that ran it.
  std::vector<uint64_t> askers;
  for (auto &caller : callers_) {
    if (caller->running()) {
      for (auto launcher : caller->launchers()) {
        if (std::ranges::find(askers, launcher) == askers.end()) {
          askers.push_back(launcher);
        }
      }
    }
  }
  co_return co_await activate(worker, std::move(askers));
}

// Lets `worker` bring a window forward, or open one that takes the focus, for the first of
// `askers` that a person is using, and says whether it may.
base::Async<bool> VmManager::activate(uint64_t worker, std::vector<uint64_t> askers) {
  if (askers.empty()) {
    co_return false;
  }
  if (!compositor_ || compositor_->finished()) {
    auto opened = co_await base::openService(executor_, "windows");
    if (!opened.ok()) {
      base::logWarning("Linux's windows do not come forward, as the compositor is unavailable: "
                       "%ld.",
                       static_cast<long>(opened.status()));
      co_return false;
    }
    compositor_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                      rpc::Compositor::kInterfaceId);
    compositor_->start();
  }
  rpc::Compositor::Client compositor(*compositor_);
  for (auto asker : askers) {
    auto request = compositor.allowActivationRequest();
    request.setSession(worker);
    request.setAsker(asker);
    auto answer = co_await request.send();
    if (answer.ok()) {
      co_return true;
    }
    // Routine where a person is not using the program.
    if (answer.status() != SystemCallError::kNotReady) {
      base::logWarning("Linux's windows do not come forward: %ld.",
                       static_cast<long>(answer.status()));
      co_return false;
    }
  }
  co_return false;
}

base::rpc::Handled Worker::forward(ForwardContext context) {
  context.results().setAllowed(co_await manager_.forward(session));
  context.reply();
  co_return;
}

base::rpc::Handled VmManager::sleep(Service::SleepingContext context) {
  auto sleeping = context.params().getSleeping();
  // Each client is held while it is asked, as its worker may end and be forgotten meanwhile.
  std::vector<std::shared_ptr<base::rpc::Client>> asked;
  for (auto &worker : workers_) {
    if (worker->started && !worker->ending && worker->guest && !worker->guest->finished()) {
      asked.push_back(worker->guest);
    }
  }
  for (auto &client : asked) {
    rpc::VmGuest::Client guest(*client);
    auto request = guest.sleepRequest();
    request.setSleeping(sleeping);
    (void)co_await request.send();
  }
  context.reply();
  co_return;
}

base::rpc::Handled VmManager::stop(Service::StoppingContext context) {
  stopping_ = context.params().getStopping();
  changed_.notify();
  if (!stopping_) {
    context.reply();
    co_return;
  }
  // Each worker saves its guest and ends, as one already saving its guest does. One that has not
  // started its guest ends at once.
  std::vector<std::shared_ptr<base::rpc::Client>> asked;
  for (auto &worker : workers_) {
    if (!worker->ending && worker->guest && !worker->guest->finished()) {
      asked.push_back(worker->guest);
    }
  }
  for (auto &client : asked) {
    rpc::VmGuest::Client guest(*client);
    (void)co_await guest.saveRequest().send();
  }
  auto running = [this] {
    return std::ranges::any_of(
        workers_, [](const auto &each) { return each->process.valid() && !each->exited; });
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

base::Async<bool> VmManager::holdWhileStopping() {
  while (stopping_) {
    co_await changed_;
  }
  co_return true;
}

base::Task VmManager::wake(std::chrono::nanoseconds after) {
  auto timer = base::Timer::create();
  timer.setAfter(after);
  co_await base::Awaitable(executor_, timer.handle());
  changed_.notify();
}

base::rpc::Handled Worker::rules(RulesContext context) {
  const auto &rules = manager_.rules();
  if (context.params().getKnown() == rules.generation) {
    waitingForRules_.emplace(std::move(context));
    co_return;
  }
  auto results = context.results();
  results.setGeneration(rules.generation);
  results.setPause(rules.pause);
  results.setSave(rules.save);
  results.setDark(rules.dark);
  results.setZone(rules.zone);
  context.reply();
  co_return;
}

void Worker::changed(const Rules &rules) {
  if (!waitingForRules_) {
    return;
  }
  auto results = waitingForRules_->results();
  results.setGeneration(rules.generation);
  results.setPause(rules.pause);
  results.setSave(rules.save);
  results.setDark(rules.dark);
  results.setZone(rules.zone);
  waitingForRules_->reply();
  waitingForRules_.reset();
}

const Rules &VmManager::rules() {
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
  appearance_ = settings::domain::open({}, "system.appearance", error);
  if (appearance_) {
    for (const auto *key : {"scheme", "schemes"}) {
      appearance_->subscribe(key, [this](std::string_view, const settings::Value *,
                                         const settings::Value *) { readRules(); });
    }
    appearanceWatcher_ = std::make_unique<settings::Watcher>(
        executor_, *appearance_, settings::Roots{}, "system.appearance",
        [](const settings::Diagnostic &error) {
          base::logWarning("The appearance settings were not applied: %s.", error.format().c_str());
        });
  }
  time_ = settings::domain::open({}, "system.time", error);
  if (time_) {
    time_->subscribe("zone", [this](std::string_view, const settings::Value *,
                                    const settings::Value *) { readRules(); });
    timeWatcher_ = std::make_unique<settings::Watcher>(
        executor_, *time_, settings::Roots{}, "system.time", [](const settings::Diagnostic &error) {
          base::logWarning("The time settings were not applied: %s.", error.format().c_str());
        });
  }
  readRules();
  return rules_;
}

// Reads the rules again, and tells each worker waiting for them if they changed.
void VmManager::readRules() {
  auto milliseconds = [&](const char *key, double unit, double fallback) {
    auto *value = settings_ ? settings_->get(key) : nullptr;
    auto amount = (value && value->isNumber()) ? value->asNumber() : fallback;
    return static_cast<uint64_t>(std::llround(std::max(amount, 0.0) * unit));
  };
  Rules read = {rules_.generation + 1, milliseconds("pauseAfter", 1000, 30),
                milliseconds("saveAfter", 60000, 5), isDark(appearance_.get()), "UTC"};
  const auto *zone = time_ ? time_->get("zone") : nullptr;
  if (zone && zone->isString()) {
    read.zone = zone->asString();
  }
  if (rules_.generation && (read.pause == rules_.pause) && (read.save == rules_.save) &&
      (read.dark == rules_.dark) && (read.zone == rules_.zone)) {
    return;
  }
  rules_ = read;
  for (auto &worker : workers_) {
    worker->changed(rules_);
  }
}

base::rpc::Handled VmManager::run(Service::RunContext context) {
  if (access(kLinuxKernel, F_OK) || access(kLinuxImage, F_OK)) {
    context.results().setStatus(static_cast<int64_t>(SystemCallError::kNotFound));
    context.reply();
    co_return;
  }
  (void)co_await holdWhileStopping();
  auto directory = co_await find(context.params().getDirectory().cStr());
  if (co_await share(directory.share) || directory.linux) {
    context.results().setDirectory(directory.path.c_str());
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

  auto *started = makeWorker();
  started->waiting.push_back(std::move(context));
  (void)co_await begin(started);
  co_return;
}

// Has the agent at the far end of `session` start an application, its ID and what it opens
// (services/vms/agent.md), and says how that went.
base::Async<SystemCallError> VmManager::startApplication(base::Channel session,
                                                         std::vector<std::string> arguments) {
  auto application = arguments.front();
  auto start = agent::Writer(agent::Type::kStart)
                   .u32(agent::kStartApplication)
                   .u16(0)
                   .u16(0)
                   .texts(arguments)
                   .texts({})
                   .text({})
                   .text({})
                   .finish();
  auto status = base::channelWrite(session.handle(), start.data(), start.size(), nullptr, 0);
  if (start.empty() || (status != SystemCallError::kSuccess)) {
    co_return start.empty() ? SystemCallError::kInvalid : status;
  }
  agent::Framer framer;
  std::string said;
  std::vector<char> buffer(agent::kMostPayload + 8);
  for (;;) {
    ChannelReceiveArguments received = {};
    received.bytes = buffer.data();
    received.size = buffer.size();
    received.mode = ChannelReadMode::kPartial;
    status = base::channelReceive(session.handle(), &received);
    if (status == SystemCallError::kNotReady) {
      (void)co_await base::Awaitable(executor_, session.handle());
      continue;
    }
    if (status != SystemCallError::kSuccess) {
      co_return status;
    }
    framer.add(buffer.data(), received.size);
    agent::Type type;
    std::string payload;
    auto malformed = false;
    while (framer.next(type, payload, malformed)) {
      agent::Reader reader(reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
      if (type == agent::Type::kOutput) {
        (void)reader.u32();
        said += reader.rest();
      } else if (type == agent::Type::kExit) {
        auto kind = reader.u32();
        auto code = reader.u32();
        if (!reader.failed() && (kind == agent::kExitCode) && !code) {
          co_return SystemCallError::kSuccess;
        }
        while (!said.empty() && (said.back() == '\n')) {
          said.pop_back();
        }
        base::logWarning("%s could not be opened in Linux: %s", application.c_str(), said.c_str());
        co_return SystemCallError::kNotFound;
      }
    }
    if (malformed) {
      co_return SystemCallError::kBadFormat;
    }
  }
}

base::rpc::Handled VmManager::open(Service::OpenContext context) {
  auto params = context.params();
  auto asker = params.getAsker();
  std::vector<std::string> arguments = {params.getApplication().cStr()};
  if (std::string url = params.getUrl().cStr(); !url.empty()) {
    arguments.push_back(std::move(url));
  }
  std::vector<std::string> files;
  for (auto file : params.getFiles()) {
    files.emplace_back(file.cStr());
  }
  auto answer = [&](SystemCallError status) {
    context.results().setStatus(static_cast<int64_t>(status));
    context.reply();
  };
  if (access(kLinuxKernel, F_OK) || access(kLinuxImage, F_OK)) {
    answer(SystemCallError::kNotFound);
    co_return;
  }
  (void)co_await holdWhileStopping();
  for (auto &file : files) {
    auto place = co_await find(file);
    if (place.path.empty()) {
      answer(SystemCallError::kNotFound);
      co_return;
    }
    if (!place.linux && !co_await share(place.share)) {
      answer(SystemCallError::kCanceled);
      co_return;
    }
    arguments.push_back(std::move(place.path));
  }
  auto [status, session] = co_await openSession(::SessionKind::COMMAND);
  if (status == SystemCallError::kSuccess) {
    if (current_ && asker) {
      (void)co_await activate(current_->session, {asker});
    }
    status = co_await startApplication(std::move(session), std::move(arguments));
  }
  answer(status);
  co_return;
}

Worker *VmManager::makeWorker() {
  // The guest resumes in it, and listens again where it did.
  servers_.close();
  auto worker = std::make_unique<Worker>(*this);
  auto *made = worker.get();
  workers_.push_back(std::move(worker));
  current_ = made;
  return made;
}

// Launches a worker makeWorker() made. If it cannot be, what waits for its guest is answered, and
// it is forgotten.
base::Async<bool> VmManager::begin(Worker *started) {
  // A worker that has agreed to end may still be saving the guest, which this one resumes.
  while (std::ranges::any_of(workers_, [&](const auto &each) {
    return (each.get() != started) && each->ending && !each->exited;
  })) {
    co_await changed_;
  }
  auto status = co_await launch(*started);
  if (status != SystemCallError::kSuccess) {
    base::logError("The worker could not be started (%d).", static_cast<int>(status));
    started->fail(SystemCallError::kUnexpected);
    std::erase_if(workers_, [started](const auto &each) { return each.get() == started; });
    launched_.notify();
    co_return false;
  }
  launched_.notify();
  executor_.spawn(watch(started));
  co_return true;
}

base::Async<std::shared_ptr<FilesLink>> VmManager::openFiles(bool start) {
  if (access(kLinuxKernel, F_OK) || access(kLinuxImage, F_OK) || (stopping_ && !start)) {
    co_return nullptr;
  }
  (void)co_await holdWhileStopping();
  // Twice, for a guest that was stopping as it was asked.
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (!current_) {
      if (!start || !co_await begin(makeWorker())) {
        co_return nullptr;
      }
    }
    auto *worker = current_;
    if (!worker || (!start && !worker->started)) {
      co_return nullptr;
    }
    while (held(worker) && !worker->started && !worker->ending) {
      co_await changed_;
    }
    if (!held(worker) || worker->ending) {
      continue;
    }
    base::ChannelPair pair;
    try {
      pair = base::Channel::create();
    } catch (const std::exception &) {
      co_return nullptr;
    }
    worker->pass(std::move(pair.first), ::SessionKind::FILES);
    auto link = std::make_shared<FilesLink>(executor_, std::move(pair.second));
    link->start();
    co_return link;
  }
  co_return nullptr;
}

void VmManager::docker(base::Channel client) {
  auto relay = std::make_shared<DockerRelay>(
      executor_, std::move(client), [this] { return openSession(::SessionKind::DOCKER); },
      [this](std::string path) { return shareBound(std::move(path)); });
  relay->start();
}

// While no guest runs, the person is asked about the network first, as for a command.
base::Async<std::pair<SystemCallError, base::Channel>>
VmManager::openSession(::SessionKind kind, uint32_t port, bool ipv6) {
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
    if (!current_ && !co_await begin(makeWorker())) {
      co_return std::pair{SystemCallError::kUnexpected, base::Channel()};
    }
    auto *worker = current_;
    while (worker && held(worker) && !worker->started && !worker->ending) {
      co_await changed_;
    }
    if (!worker || !held(worker) || worker->ending) {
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
    worker->pass(std::move(pair.first), kind, port, ipv6);
    co_return std::pair{SystemCallError::kSuccess, std::move(pair.second)};
  }
  co_return std::pair{SystemCallError::kUnexpected, base::Channel()};
}

// Shares the folder holding `path`, which a container or volume binds and names the host's, as a
// command's folder is shared: the folder the nearest directory there that exists is in, since the
// engine makes the rest in Linux. See services/vms.md#docker.
base::Async<bool> VmManager::shareBound(std::string path) {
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
  // A path under /Home resolves through the host's link to /User/Home, which Linux has too. Linux's
  // own home directory is not there, so one bound by its path on the host is not shared.
  auto place = co_await apart([directory, home = homePath_]() mutable {
    for (;;) {
      struct stat status = {};
      if (directory.empty() || (stat(directory.c_str(), &status) == 0 && S_ISDIR(status.st_mode))) {
        break;
      }
      directory.resize(directory.rfind('/'));
    }
    return findPlace(directory.empty() ? "/" : directory, home);
  });
  co_return co_await share(place.share);
}

void VmManager::guestStarted() {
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

base::Task VmManager::attach() {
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
  homePath_ = answered.results().getTarget().cStr();
  base::logInfo("Linux's files are at %s.", homePath_.c_str());
}

base::rpc::Handled VmManager::guests(Service::GuestsContext context) {
  // Asked one at a time: there is seldom more than one. Each client is held while it is asked, as
  // its worker may end and be forgotten meanwhile.
  std::vector<std::pair<uint64_t, std::shared_ptr<base::rpc::Client>>> asked;
  for (auto &worker : workers_) {
    if (worker->started && !worker->ending && worker->guest && !worker->guest->finished()) {
      asked.emplace_back(worker->process.id(), worker->guest);
    }
  }
  std::vector<std::pair<uint64_t, std::unique_ptr<capnp::MallocMessageBuilder>>> answers;
  auto processes = context.params().getProcesses();
  for (auto &[identity, client] : asked) {
    rpc::VmGuest::Client guest(*client);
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

base::Async<SystemCallError> VmManager::launch(Worker &worker) {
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
  // The log, the channels, what Linux keeps, the folders shared with it, the network it may reach,
  // listeners for its servers, the GPU, whose driver is told the worker's contexts are a virtual
  // machine's (drivers/gpu.md), and what the windows of Linux's programs need
  // (services/vms/bridge.md): no other files and no other services. Without the user volume there
  // is nothing to keep, and the guest starts without its disk.
  auto state = ((mkdir("/User/State", 0755) == 0) || (errno == EEXIST)) &&
               ((mkdir(kLinuxState, 0700) == 0) || (errno == EEXIST));
  if (!state) {
    base::logWarning("Linux will keep nothing: %s could not be made (%s).", kLinuxState,
                     strerror(errno));
  }
  auto kept = co_await approved();
  worker.folders = std::move(kept.folders);
  worker.local = kept.local;
  worker.internet = kept.internet;
  worker.home = homePath_;
  auto granted = static_cast<unsigned>(worker.folders.size()) + 2 + (state ? 1 : 0) +
                 (worker.home.empty() ? 0 : 1);

  rpc::Loader::Client loader(*loader_);
  auto launch = loader.launchRequest();
  launch.setName(kWorkerProgram);
  launch.initArguments(1).set(0, "VmWorker");
  // Asked to end as the machine stops, which nothing else would ask of it.
  launch.setBackground(true);
  // Its windows are Linux's.
  launch.setLinux(true);
  auto restriction = launch.initRestriction();
  std::vector<const char *> given = {
      "logger",  "vfs",        "network:guests", "devices:gpu", "devices:gpu-guest",
      "windows", "power.hold", "audio",          "open",        "open:entries",
      "stats"};
  if (worker.local) {
    given.push_back("network:local");
  }
  if (worker.internet) {
    given.push_back("network:internet");
  }
  auto uses = restriction.initUses(static_cast<unsigned>(given.size()));
  for (unsigned index = 0; index < uses.size(); ++index) {
    uses.set(index, given[index]);
  }
  restriction.setView(true);
  auto files = restriction.initFiles(granted);
  unsigned index = 0;
  // The files a dialog offers are of the types a program in Linux names.
  files[index++].setPath(applications::kTypesPath);
  // The time zone Linux is given.
  files[index++].setPath(kZoneDirectory);
  if (state) {
    files[index].setPath(kLinuxState);
    files[index++].setWrite(true);
  }
  // Which the worker only names, to the host's programs, as what is there comes from itself.
  if (!worker.home.empty()) {
    files[index].setPath(worker.home.c_str());
    files[index++].setWrite(true);
  }
  for (const auto &[path, write] : worker.folders) {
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
  worker.process = launched.handles.process.take();
  worker.session = launched.results().getSession();
  worker.server = std::make_unique<rpc::VmHost::Server>(executor_, std::move(pair.first), worker);
  worker.server->start();
  worker.guest = std::make_shared<base::rpc::Client>(executor_, std::move(status.first),
                                                     rpc::VmGuest::kInterfaceId);
  worker.guest->start();
  co_return SystemCallError::kSuccess;
}

// What is kept for Linux that it can be given: the folders a view may hold that are directories,
// and the network. Nothing if the Policy service cannot say.
base::Async<VmManager::Access> VmManager::approved() {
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
      found.folders.emplace_back(folder.getPath().cStr(), folder.getWrite());
    }
    found.folders = co_await apart([folders = std::move(found.folders), home = homePath_] {
      std::vector<std::pair<std::string, bool>> kept;
      for (const auto &[path, write] : folders) {
        struct stat status = {};
        if (filesystem::view::checkPath(path) && !filesystem::view::withheld(path) &&
            (home.empty() || !filesystem::view::holds(home, path)) &&
            (stat(path.c_str(), &status) == 0) && S_ISDIR(status.st_mode)) {
          kept.emplace_back(filesystem::view::normal(path), write);
        }
      }
      return kept;
    });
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
// running one's worker is given whatever folders are approved that it does not see, and told
// them. See services/vms.md#shared-folders.
base::Async<bool> VmManager::share(std::string folder) {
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

  // A worker launching may have read the folders before this one was approved.
  while (current_ && !current_->ending && !current_->session) {
    co_await launched_;
  }
  auto *worker = current_;
  if (!worker || worker->ending || holdsPath(worker->folders, folder)) {
    co_return true;
  }
  auto folders = (co_await approved()).folders;
  if (!held(worker) || worker->ending) {
    co_return true;
  }
  // Folders taken away meanwhile stay, as the worker's view keeps them until it ends.
  std::vector<std::pair<std::string, bool>> added;
  for (const auto &each : folders) {
    if (!holdsPath(worker->folders, each.first)) {
      added.push_back(each);
    }
  }
  if (!added.empty()) {
    rpc::Loader::Client loader(*loader_);
    auto widen = loader.shareRequest();
    widen.setSession(worker->session);
    auto paths = widen.initPaths(static_cast<unsigned>(added.size()));
    for (unsigned index = 0; index < paths.size(); ++index) {
      paths.set(index, added[index].first.c_str());
    }
    auto widened = co_await widen.send();
    if (!widened.ok()) {
      base::logWarning("The worker could not be given %s (%d).", folder.c_str(),
                       static_cast<int>(widened.status()));
      co_return false;
    }
    if (!held(worker) || worker->ending) {
      co_return true;
    }
  }
  worker->folders.insert(worker->folders.end(), added.begin(), added.end());
  const auto &shared = worker->folders;
  auto guest = worker->guest;
  rpc::VmGuest::Client client(*guest);
  auto told = client.shareRequest();
  auto list = told.initFolders(static_cast<unsigned>(shared.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    list[index].setPath(shared[index].first.c_str());
    list[index].setWrite(shared[index].second);
  }
  co_return (co_await told.send()).ok();
}

void VmManager::keepPorts(const std::vector<uint32_t> &ports) {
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

void VmManager::listenSaved() {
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

base::Task VmManager::watch(Worker *worker) {
  (void)co_await base::Awaitable(executor_, worker->process.handle());
  if (!worker->started) {
    worker->fail(SystemCallError::kUnexpected);
  }
  worker->exited = true;
  // A guest saved as it ended still answers at its servers' ports.
  if (!worker->ports.empty() && !current_ && (access(kGuestState, F_OK) == 0)) {
    servers_.listen(worker->ports);
  }
  retire(*worker);
  worker->ending = true;
  if (worker->server) {
    worker->server->close();
  }
  // Kept until its server has nothing left to answer.
  std::erase_if(workers_, [](const std::unique_ptr<Worker> &each) {
    return each->ending && (!each->server || (each->server->finished() && each->server->idle()));
  });
}

// What the namespace mounts the volume of Linux's files through.
class FileSystemService final : public rpc::FileSystem::Service {
public:
  explicit FileSystemService(VmManager &manager) : manager_(manager) {}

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
    return (source == kHomeSource) ? manager_.home() : nullptr;
  }

  VmManager &manager_;
};

// Answers the Loader's Provider.connect for its services: a VmManager channel for `vms`, the
// namespace's FileSystem channel for filesystem.linux, and a connection to Docker's socket for
// vms.docker.
class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, VmManager &manager)
      : executor_(executor), manager_(manager), files_(manager) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::string_view service = context.params().getService().cStr();
    if (service == kFileSystemService) {
      auto server = std::make_unique<rpc::FileSystem::Server>(
          executor_, context.paramHandles.client.take(), files_);
      server->start();
      fileSystems_.push_back(std::move(server));
    } else if (service == kDockerService) {
      manager_.docker(context.paramHandles.client.take());
    } else {
      Allowed allowed;
      for (auto given : context.params().getScopes()) {
        std::string_view scope = given.cStr();
        allowed.power = allowed.power || (scope == kPowerScope);
        allowed.open = allowed.open || (scope == kOpenScope);
      }
      std::vector<uint64_t> launchers;
      for (auto launcher : context.params().getLaunchers()) {
        launchers.push_back(launcher);
      }
      manager_.connect(context.paramHandles.client.take(), allowed, std::move(launchers));
    }
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  VmManager &manager_;
  FileSystemService files_;
  std::vector<std::unique_ptr<rpc::FileSystem::Server>> fileSystems_;
};
} // namespace
} // namespace desktop::vms::manager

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
    desktop::vms::manager::VmManager manager(executor);
    desktop::vms::manager::Provider provided(executor, manager);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();
    // Started at boot to mount Linux's files once Linux has kept some: its disk is made as it
    // first starts.
    if (!access(desktop::vms::kLinuxKernel, F_OK) && !access(desktop::vms::kLinuxDisk, F_OK)) {
      executor.spawn(manager.attach());
    }
    if (!access(desktop::vms::kLinuxKernel, F_OK)) {
      manager.listenSaved();
    }
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("VmManager stopped: %s.", thrown.what());
    return 1;
  }
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Machines service
 *   Desktop Machines Service
 **********************************************************/
#include "machines.h"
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
#include <base/username.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <capnp/message.h>
#include <deque>
#include <errno.h>
#include <fcntl.h>
#include <filesystem/view.h>
#include <limits.h>
#include <loader.rpc.h>
#include <machines.rpc.h>
#include <memory>
#include <optional>
#include <policy.rpc.h>
#include <service_registry.rpc.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

// Starts the Linux guest's monitor when a command is asked for, and gives it the guest, the files
// to start, and each command's session. See services/machines.md.
namespace desktop::machines::service {
namespace {

// The guest's memory: half the computer's, within these bounds. Its pages cost nothing until the
// guest touches them.
constexpr uint64_t kLeastMemory = uint64_t{512} << 20;
constexpr uint64_t kMostMemory = uint64_t{4} << 30;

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

// A monitor, from its start until it ends, and the sessions given to it.
class Monitor final : public rpc::MachineHost::Service {
public:
  explicit Monitor(Machines &machines) : machines_(machines) {}

  base::rpc::Handled start(StartContext context) override;
  base::rpc::Handled next(NextContext context) override;
  base::rpc::Handled stop(StopContext context) override;

  // Gives the monitor a new session, and answers its caller with the other end.
  void give(rpc::Machines::Service::RunContext context);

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

  // Whether the monitor has agreed to end, after which it is given nothing.
  bool ending = false;

private:
  Machines &machines_;
  std::deque<base::Channel> queued_;
  std::optional<NextContext> asking_;
  uint64_t given_ = 0;
};

class Machines final : public rpc::Machines::Service {
public:
  explicit Machines(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled run(RunContext context) override;
  base::rpc::Handled guests(GuestsContext context) override;

  // Serves a caller.
  void connect(base::Channel channel) {
    std::erase_if(callers_, [](const std::unique_ptr<rpc::Machines::Server> &caller) {
      return caller->finished() && caller->idle();
    });
    auto caller = std::make_unique<rpc::Machines::Server>(executor_, std::move(channel), *this);
    caller->start();
    callers_.push_back(std::move(caller));
  }

  // The monitor that is no longer the one to give sessions to.
  void retire(Monitor &monitor) {
    if (current_ == &monitor) {
      current_ = nullptr;
    }
  }

private:
  // What is approved for Linux.
  struct Access {
    std::vector<std::pair<std::string, bool>> folders;
    bool local = false;
    bool internet = false;
  };

  base::Async<SystemCallError> launch(Monitor &monitor);
  base::Async<Access> approved();
  base::Async<bool> share(std::string folder);
  bool held(Monitor *monitor) const {
    return std::ranges::any_of(monitors_, [&](const auto &each) { return each.get() == monitor; });
  }
  base::Task watch(Monitor *monitor);

  base::Executor &executor_;
  std::unique_ptr<base::rpc::Client> loader_;
  std::vector<std::unique_ptr<rpc::Machines::Server>> callers_;
  std::vector<std::unique_ptr<Monitor>> monitors_;
  Monitor *current_ = nullptr;

  // Notified as each launch ends, which a folder shared meanwhile waits for.
  base::Waiters launched_{executor_};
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

base::rpc::Handled Monitor::start(StartContext context) {
  auto results = context.results();
  if (started || ending) {
    results.setStatus(static_cast<int64_t>(SystemCallError::kExists));
    context.reply();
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
  auto bytes = std::clamp<uint64_t>(static_cast<uint64_t>(std::max<long>(pages, 0)) * 4096 / 2,
                                    kLeastMemory, kMostMemory) &
               ~uint64_t{(2 << 20) - 1};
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
  const char *user = getlogin();
  results.setUser((user && base::isUserName(user)) ? user : base::kDefaultUserName);
  auto shared = results.initFolders(static_cast<unsigned>(folders.size()));
  for (unsigned index = 0; index < shared.size(); ++index) {
    shared[index].setPath(folders[index].first.c_str());
    shared[index].setWrite(folders[index].second);
  }
  results.setLocal(local);
  results.setInternet(internet);
  context.reply();

  started = true;
  auto callers = std::move(waiting);
  waiting.clear();
  for (auto &caller : callers) {
    give(std::move(caller));
  }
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
  if (asking_) {
    asking_->handles.session = std::move(pair.first);
    asking_->reply();
    asking_.reset();
    ++given_;
  } else {
    queued_.push_back(std::move(pair.first));
  }
  context.results().setStatus(static_cast<int64_t>(SystemCallError::kSuccess));
  context.handles.session = std::move(pair.second);
  context.reply();
}

void Monitor::fail(SystemCallError status) {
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
    context.handles.session = std::move(queued_.front());
    queued_.pop_front();
    ++given_;
    context.reply();
    co_return;
  }
  asking_.emplace(std::move(context));
  co_return;
}

base::rpc::Handled Monitor::stop(StopContext context) {
  bool granted = (context.params().getReceived() == given_) && queued_.empty() && waiting.empty();
  if (granted) {
    ending = true;
    asking_.reset();
    machines_.retire(*this);
  }
  context.results().setGranted(granted);
  context.reply();
  co_return;
}

base::rpc::Handled Machines::run(RunContext context) {
  if (access(kLinuxKernel, F_OK) || access(kLinuxImage, F_OK)) {
    context.results().setStatus(static_cast<int64_t>(SystemCallError::kNotFound));
    context.reply();
    co_return;
  }
  auto directory = resolve(context.params().getDirectory().cStr());
  if (co_await share(folderFor(directory))) {
    context.results().setDirectory(directory.c_str());
  }
  if (current_ && current_->started) {
    current_->give(std::move(context));
    co_return;
  }
  if (current_) {
    current_->waiting.push_back(std::move(context));
    co_return;
  }

  auto monitor = std::make_unique<Monitor>(*this);
  auto *started = monitor.get();
  monitors_.push_back(std::move(monitor));
  current_ = started;
  started->waiting.push_back(std::move(context));
  auto status = co_await launch(*started);
  if (status != SystemCallError::kSuccess) {
    base::logError("The monitor could not be started (%d).", static_cast<int>(status));
    started->fail(SystemCallError::kUnexpected);
    std::erase_if(monitors_, [started](const auto &each) { return each.get() == started; });
    launched_.notify();
    co_return;
  }
  launched_.notify();
  executor_.spawn(watch(started));
  co_return;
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

base::Task Machines::watch(Monitor *monitor) {
  (void)co_await base::Awaitable(executor_, monitor->process.handle());
  if (!monitor->started) {
    monitor->fail(SystemCallError::kUnexpected);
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

class Provider : public rpc::Provider::Service {
public:
  explicit Provider(Machines &machines) : machines_(machines) {}

  base::rpc::Handled connect(ConnectContext context) override {
    machines_.connect(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

private:
  Machines &machines_;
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
    desktop::machines::service::Provider provided(machines);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The Machines service stopped: %s.", thrown.what());
    return 1;
  }
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

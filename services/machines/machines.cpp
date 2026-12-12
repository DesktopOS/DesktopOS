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
#include <capnp/message.h>
#include <deque>
#include <errno.h>
#include <fcntl.h>
#include <loader.rpc.h>
#include <machines.rpc.h>
#include <memory>
#include <optional>
#include <service_registry.rpc.h>
#include <string.h>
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
  // The monitor's own server, which says what the guest is doing.
  std::shared_ptr<base::rpc::Client> guest;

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
  base::Async<SystemCallError> launch(Monitor &monitor);
  base::Task watch(Monitor *monitor);

  base::Executor &executor_;
  std::unique_ptr<base::rpc::Client> loader_;
  std::vector<std::unique_ptr<rpc::Machines::Server>> callers_;
  std::vector<std::unique_ptr<Monitor>> monitors_;
  Monitor *current_ = nullptr;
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
    co_return;
  }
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
  rpc::Loader::Client loader(*loader_);
  auto launch = loader.launchRequest();
  launch.setName(kMonitorProgram);
  launch.initArguments(1).set(0, "Monitor");
  // Asked to end as the machine stops, which nothing else would ask of it.
  launch.setBackground(true);
  // The log, the channels and what Linux keeps: no other files and no other services. Without the
  // user volume there is nothing to keep, and the guest starts without its disk.
  auto state = ((mkdir("/User/State", 0755) == 0) || (errno == EEXIST)) &&
               ((mkdir(kLinuxState, 0700) == 0) || (errno == EEXIST));
  auto restriction = launch.initRestriction();
  auto uses = restriction.initUses(state ? 2 : 1);
  uses.set(0, "logger");
  if (state) {
    uses.set(1, "vfs");
  }
  restriction.setView(true);
  auto files = restriction.initFiles(state ? 1 : 0);
  if (state) {
    files[0].setPath(kLinuxState);
    files[0].setWrite(true);
  } else {
    base::logWarning("Linux will keep nothing: %s could not be made (%s).", kLinuxState,
                     strerror(errno));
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
  monitor.server =
      std::make_unique<rpc::MachineHost::Server>(executor_, std::move(pair.first), monitor);
  monitor.server->start();
  monitor.guest = std::make_shared<base::rpc::Client>(executor_, std::move(status.first),
                                                      rpc::MachineGuest::kInterfaceId);
  monitor.guest->start();
  co_return SystemCallError::kSuccess;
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

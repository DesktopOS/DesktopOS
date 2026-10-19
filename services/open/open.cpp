/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Opening programs as themselves
 *   Desktop Open Service
 **********************************************************/
#include <algorithm>
#include <applications/catalog.h>
#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <filesystem/view.h>
#include <loader.rpc.h>
#include <memory>
#include <open.rpc.h>
#include <open/intent.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// The broker of security.md: opens programs as themselves, with what their declarations give them
// rather than their caller's authority, and hands them typed intents rather than arguments. It
// holds loader:open, which only it does. See services/open.md.
namespace desktop::open {
namespace {

// The scope of `open` that lets a caller run command lines, which only the desktop's launcher
// holds.
constexpr const char *kCommandScope = "command";

// What a launch through the Loader asks for, beyond the program and its arguments.
struct Opening {
  std::string name;
  std::vector<std::string> arguments;
  Intent intent;

  // The session whose files the intent's are, which must see them.
  uint64_t grantor = 0;

  // Whether a program that opens no windows runs in a Terminal of its own.
  bool terminal = true;
};

// Opens programs through the Loader, for every caller.
class Broker {
public:
  explicit Broker(base::Executor &executor) : executor_(executor) {}

  base::Executor &executor() { return executor_; }

  // The installed application `path` names, with the entry `entry` names, or null. The catalog is
  // read again each time, so a bundle installed since is found; the system's manifests are read
  // once, since the system volume is sealed.
  const applications::Entry *installed(const std::string &path, const std::string &entry) {
    catalog_.read();
    for (const auto &found : catalog_.entries()) {
      if ((found.path == path) && (entry.empty() || (found.name == entry))) {
        return &found;
      }
    }
    return nullptr;
  }

  // Starts a program as itself and returns its process, or an invalid process with `status` saying
  // why not.
  base::Async<base::Process> open(Opening opening, SystemCallError &status) {
    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok()) {
      status = opened.status();
      co_return base::Process();
    }

    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(transport);
    transport.start();

    auto request = loader.launchRequest();
    request.setName(opening.name.c_str());
    auto arguments = request.initArguments(static_cast<unsigned>(opening.arguments.size()));
    for (unsigned index = 0; index < arguments.size(); ++index) {
      arguments.set(index, opening.arguments[index].c_str());
    }
    request.setOpen(true);

    // A program that opens no windows runs in a Terminal, as a person starting it expects, unless
    // it has an intent to take, which a Terminal could not pass on.
    request.setTerminal(opening.terminal && opening.intent.empty());
    if (!opening.intent.empty()) {
      auto grants = request.initGrants(static_cast<unsigned>(opening.intent.files.size()));
      for (unsigned index = 0; index < grants.size(); ++index) {
        grants[index].setPath(opening.intent.files[index].path.c_str());
        grants[index].setWrite(opening.intent.files[index].write);
      }
      request.setGrantor(opening.grantor);

      auto intent = sendIntent(opening.intent);
      if (!intent.valid()) {
        transport.stop();
        status = SystemCallError::kNoMemory;
        co_return base::Process();
      }
      request.initHandleIds(1).set(0, base::kIntentStartupHandle);
      request.handles.handles.emplace_back(
          base::OwnedHandle(Handle(static_cast<uint64_t>(intent.release()))));
    }

    auto launched = co_await request.send();
    transport.stop();
    if (!launched.ok()) {
      status = launched.status();
      base::logWarning("%s could not be opened: %ld.", opening.name.c_str(),
                       static_cast<long>(status));
      co_return base::Process();
    }
    status = SystemCallError::kSuccess;
    co_return launched.handles.process.take();
  }

private:
  base::Executor &executor_;
  applications::Catalog catalog_;
};

// Whether an intent is within the bounds one may carry, with paths a view could hold.
bool checkIntent(const Intent &intent) {
  if ((intent.url.size() > Intent::kMaximumUrl) || (intent.files.size() > Intent::kMaximumFiles)) {
    return false;
  }
  return std::ranges::all_of(
      intent.files, [](const IntentFile &file) { return filesystem::view::checkPath(file.path); });
}

// One caller's connection, which knows who the caller is from what the Loader said as it connected.
class Connection final : public rpc::Open::Service {
public:
  Connection(Broker &broker, uint64_t session, std::string application, bool mayCommand)
      : broker_(broker), session_(session), application_(std::move(application)),
        mayCommand_(mayCommand) {}

  base::rpc::Handled application(ApplicationContext context) override {
    std::string path = context.params().getPath().cStr();
    std::string name = context.params().getEntry().cStr();

    Opening opening;
    opening.grantor = session_;
    auto given = context.params().getIntent();
    opening.intent.url = given.getUrl().cStr();
    opening.intent.type = given.getType().cStr();
    for (auto file : given.getFiles()) {
      opening.intent.files.push_back({file.getPath().cStr(), file.getWrite()});
    }
    if (!checkIntent(opening.intent)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    const auto *entry = broker_.installed(path, name);
    if (!entry) {
      base::logWarning("%s asked to open %s, which is not an installed application%s%s.",
                       application_.c_str(), path.c_str(), name.empty() ? "" : " with the entry ",
                       name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    opening.name = entry->path;
    opening.arguments.push_back(entry->program);
    if (!name.empty()) {
      opening.arguments.insert(opening.arguments.end(), entry->arguments.begin(),
                               entry->arguments.end());
    }

    auto status = SystemCallError::kSuccess;
    auto process = co_await broker_.open(std::move(opening), status);
    if (!process.valid()) {
      context.fail(status);
      co_return;
    }
    reply(context, process);
    co_return;
  }

  base::rpc::Handled command(CommandContext context) override {
    if (!mayCommand_) {
      base::logWarning("%s asked to run a command without open:command.", application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    Opening opening;
    for (auto argument : context.params().getArguments()) {
      opening.arguments.emplace_back(argument.cStr());
    }
    if (opening.arguments.empty() || opening.arguments.front().empty()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    opening.name = opening.arguments.front();
    opening.terminal = context.params().getTerminal();

    auto status = SystemCallError::kSuccess;
    auto process = co_await broker_.open(std::move(opening), status);
    if (!process.valid()) {
      context.fail(status);
      co_return;
    }

    reply(context, process);
    co_return;
  }

  base::rpc::Handled choose(ChooseContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  base::rpc::Handled redeem(RedeemContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  base::rpc::Handled forget(ForgetContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

private:
  // Replies with what waiting for the process and reading its exit code need, and no more.
  template <typename Context> static void reply(Context &context, const base::Process &process) {
    try {
      context.handles.process =
          process.duplicate(ProcessRights::kObserve | ProcessRights::kTransfer);
    } catch (const std::exception &thrown) {
      context.fail(base::errorOf(thrown));
      return;
    }
    context.reply();
  }

  Broker &broker_;
  const uint64_t session_;
  const std::string application_;
  const bool mayCommand_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Broker &broker)
      : executor_(executor), broker_(broker) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::erase_if(callers_, [](const Caller &caller) {
      return caller.server->finished() && caller.server->idle();
    });

    auto mayCommand = false;
    for (auto scope : context.params().getScopes()) {
      mayCommand = mayCommand || (std::string_view(scope.cStr()) == kCommandScope);
    }

    Caller caller;
    caller.connection =
        std::make_unique<Connection>(broker_, context.params().getSession(),
                                     context.params().getApplication().cStr(), mayCommand);
    caller.server = std::make_unique<rpc::Open::Server>(
        executor_, context.paramHandles.client.take(), *caller.connection);
    caller.server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

private:
  // The server is declared after what it answers through, so it is destroyed first.
  struct Caller {
    std::unique_ptr<Connection> connection;
    std::unique_ptr<rpc::Open::Server> server;
  };

  base::Executor &executor_;
  Broker &broker_;
  std::vector<Caller> callers_;
};
} // namespace
} // namespace desktop::open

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
    desktop::open::Broker broker(executor);
    desktop::open::ProviderImplementation provided(executor, broker);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();

    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The Open service stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}

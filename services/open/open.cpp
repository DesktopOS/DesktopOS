/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Opening programs as themselves
 *   Desktop Open Service
 **********************************************************/
#include "chooser.h"
#include "grants.h"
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
#include <ctime>
#include <filesystem/name.h>
#include <filesystem/view.h>
#include <loader.rpc.h>
#include <memory>
#include <open.rpc.h>
#include <open/intent.h>
#include <optional>
#include <policy.rpc.h>
#include <service_registry.rpc.h>
#include <settings/state.h>
#include <string>
#include <unistd.h>
#include <vector>

// The broker of security.md: opens programs as themselves, with what their declarations give them
// rather than their caller's authority, and hands them typed intents rather than arguments. It
// holds loader:open, which only it does. See services/open.md.
namespace desktop::open {
namespace {

// The scope of `open` that lets a caller run command lines, which only the desktop's launcher
// holds.
constexpr const char *kCommandScope = "command";

// Where the files given to programs are kept, which no file view lets be written (kProtected in
// services/vfs/vfs.cpp).
constexpr const char *kProgram = "Open";
constexpr const char *kGrantsFile = "Grants.json";

int64_t now() { return static_cast<int64_t>(std::time(nullptr)); }

// A token no one can guess: 128 random bits in hexadecimal.
std::string newToken() {
  uint8_t bytes[16] = {};
  if (getentropy(bytes, sizeof(bytes)) != 0) {
    return {};
  }
  std::string token;
  for (auto byte : bytes) {
    constexpr const char *kDigits = "0123456789abcdef";
    token += kDigits[byte >> 4];
    token += kDigits[byte & 15];
  }
  return token;
}

// Where bundles are installed, each an application of its own. See
// library/loader.md#installed-bundles.
constexpr std::string_view kInstalledBundles = "/User/Apps";

// What a person approved of an installed application's declaration, which its opening carries. See
// Loader.launch's `approval`.
struct Approval {
  std::vector<std::string> uses;
  bool jit = false;
  std::vector<IntentFile> files;
};

// What a launch through the Loader asks for, beyond the program and its arguments.
struct Opening {
  std::string name;
  std::vector<std::string> arguments;
  Intent intent;

  // The session whose files the intent's are, which must see them.
  uint64_t grantor = 0;

  // Whether a program that opens no windows runs in a Terminal of its own.
  bool terminal = true;

  // For an installed application, what the person approved of what it declares.
  std::optional<Approval> approval;
};

// Opens programs through the Loader, for every caller.
class Broker {
public:
  explicit Broker(base::Executor &executor) : executor_(executor) {}

  base::Executor &executor() { return executor_; }
  Look &look() { return look_; }

  // Adds a file to what the running program `session` sees, through the Loader.
  base::Async<SystemCallError> widen(uint64_t session, std::string path, bool write) {
    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok()) {
      co_return opened.status();
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(transport);
    transport.start();
    auto request = loader.widenRequest();
    request.setSession(session);
    auto grants = request.initGrants(1);
    grants[0].setPath(path.c_str());
    grants[0].setWrite(write);
    auto widened = co_await request.send();
    transport.stop();
    co_return widened.status();
  }

  // The files given to programs, read from where they are kept the first time they are needed.
  Grants &grants() {
    if (!grantsRead_) {
      grantsRead_ = true;
      settings::Value value;
      settings::Diagnostic error;
      auto missing = false;
      if (settings::state::read(settings::state::file(kProgram, kGrantsFile), value, missing,
                                error) &&
          !grants_.load(value)) {
        base::logWarning("The files given to programs could not be read, so none are kept.");
      } else if (!missing && !error.message.empty()) {
        base::logWarning("The files given to programs could not be read: %s.",
                         error.format().c_str());
      }
    }
    return grants_;
  }

  // Keeps what grants() holds, which a later run of each program redeems.
  void keep() {
    settings::Diagnostic error;
    if (!settings::state::write(settings::state::file(kProgram, kGrantsFile), grants_.save(),
                                error)) {
      base::logWarning("The files given to programs could not be kept: %s.",
                       error.format().c_str());
    }
  }

  // What the installed application whose program is at `program` may have of what it declares,
  // which the Policy service answers, asking the person on the trusted path if it has not yet.
  base::Async<SystemCallError> review(const std::string &program, Approval &approval) {
    auto opened = co_await base::openService(executor_, "policy");
    if (!opened.ok()) {
      co_return opened.status();
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::Policy::kInterfaceId);
    rpc::Policy::Client policy(transport);
    transport.start();
    auto request = policy.reviewRequest();
    request.setProgram(program.c_str());
    auto reviewed = co_await request.send();
    if (reviewed.ok()) {
      auto approved = reviewed.results().getApproval();
      for (auto use : approved.getUses()) {
        approval.uses.emplace_back(use.cStr());
      }
      approval.jit = approved.getJit();
      for (auto folder : approved.getFiles()) {
        approval.files.push_back({folder.getPath().cStr(), folder.getWrite()});
      }
    }
    transport.stop();
    co_return reviewed.status();
  }

  // The installed bundle's program that the command name `name` starts, or empty for one that is
  // not: a bare name starts /User/Apps/<name>/<name> before a system program of that name, as the
  // Loader resolves it, and an absolute path is one where it names a bundle's program directly in
  // /User/Apps. The catalog's spelling is used where it lists the bundle, so the application is
  // named the same however it is typed.
  std::string installedProgram(const std::string &name) {
    namespace view = filesystem::view;
    std::string path;
    if (!name.starts_with('/')) {
      if (name.empty() || (name.find('/') != std::string::npos) || (name == ".") ||
          (name == "..")) {
        return {};
      }
      path = std::string(kInstalledBundles) + "/" + name + "/" + name;
      if (access(path.c_str(), F_OK) != 0) {
        return {};
      }
    } else {
      auto parts = view::components(name);
      if (!view::checkPath(name) || !view::holds(kInstalledBundles, name) ||
          (parts.size() != view::components(kInstalledBundles).size() + 2) ||
          !filesystem::sameName(parts[parts.size() - 1], parts[parts.size() - 2])) {
        return {};
      }
      path = name;
    }
    catalog_.read();
    for (const auto &entry : catalog_.entries()) {
      if (filesystem::sameName(entry.path, path)) {
        return entry.path;
      }
    }
    return path;
  }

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
    if (opening.approval) {
      auto approval = request.initApproval();
      approval.setGiven(true);
      auto uses = approval.initUses(static_cast<unsigned>(opening.approval->uses.size()));
      for (unsigned index = 0; index < uses.size(); ++index) {
        uses.set(index, opening.approval->uses[index].c_str());
      }
      approval.setJit(opening.approval->jit);
      auto folders = approval.initFiles(static_cast<unsigned>(opening.approval->files.size()));
      for (unsigned index = 0; index < folders.size(); ++index) {
        folders[index].setPath(opening.approval->files[index].path.c_str());
        folders[index].setWrite(opening.approval->files[index].write);
      }
    }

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
      // A name that runs nothing is usually a mistyped command, which the caller reports.
      if (status == SystemCallError::kNotFound) {
        base::logInfo("%s names nothing to open.", opening.name.c_str());
      } else {
        base::logWarning("%s could not be opened: %ld.", opening.name.c_str(),
                         static_cast<long>(status));
      }
      co_return base::Process();
    }
    status = SystemCallError::kSuccess;
    co_return launched.handles.process.take();
  }

private:
  base::Executor &executor_;
  applications::Catalog catalog_;
  Look look_;
  Grants grants_;
  bool grantsRead_ = false;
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
    if (auto status = co_await approve(opening); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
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
    if (auto status = co_await approve(opening); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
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

  // The powerbox: a file dialog in a dialog of the caller's window, and the file chosen given to
  // the caller as it is answered. See services/open.md#the-powerbox.
  base::rpc::Handled choose(ChooseContext context) override {
    auto window = context.paramHandles.dialog.take();
    if (!window.valid() || application_.empty()) {
      context.fail(window.valid() ? SystemCallError::kAccessDenied : SystemCallError::kInvalid);
      co_return;
    }

    ui::files::FileDialog::Request request;
    auto save = context.params().getMode() == ::DialogMode::SAVE;
    request.mode = save ? ui::files::FileDialog::Mode::Save : ui::files::FileDialog::Mode::Open;
    request.title = context.params().getTitle().cStr();
    request.path = context.params().getPath().cStr();
    request.name = context.params().getName().cStr();
    for (auto filter : context.params().getFilters()) {
      auto &kept = request.filters.emplace_back();
      kept.name = filter.getName().cStr();
      for (auto extension : filter.getExtensions()) {
        kept.extensions.emplace_back(extension.cStr());
      }
    }

    // Stopped if the caller goes while it is shown.
    auto chooser =
        std::make_unique<Chooser>(broker_.executor(), broker_.look(), std::move(request));
    choosers_.push_back(chooser.get());
    if (ended_) {
      chooser->stop();
    }
    auto chosen = co_await chooser->run(std::move(window));
    std::erase(choosers_, chooser.get());
    chooser.reset();
    if (!chosen) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    if (auto status = co_await broker_.widen(session_, *chosen, save);
        status != SystemCallError::kSuccess) {
      base::logWarning("%s could not be given %s: %ld.", application_.c_str(), chosen->c_str(),
                       static_cast<long>(status));
      context.fail(status);
      co_return;
    }

    // Kept for a later run of an application, under the token the program holds. A program that
    // is not one is given the file and no token.
    if (!keptFor(application_)) {
      context.results().setPath(chosen->c_str());
      context.reply();
      co_return;
    }
    auto token = newToken();
    if (token.empty()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    const auto &grant = broker_.grants().add(application_, *chosen, save, token, now());
    context.results().setPath(grant.path.c_str());
    context.results().setToken(grant.token.c_str());
    broker_.keep();
    context.reply();
    co_return;
  }

  base::rpc::Handled redeem(RedeemContext context) override {
    std::string token = context.params().getToken().cStr();
    const auto *grant =
        keptFor(application_) ? broker_.grants().use(application_, token, now()) : nullptr;
    if (!grant) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto path = grant->path;
    auto write = grant->write;
    broker_.keep();

    if (auto status = co_await broker_.widen(session_, path, write);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setPath(path.c_str());
    context.results().setWrite(write);
    context.reply();
    co_return;
  }

  base::rpc::Handled forget(ForgetContext context) override {
    if (!keptFor(application_) ||
        !broker_.grants().forget(application_, context.params().getToken().cStr())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    broker_.keep();
    context.reply();
    co_return;
  }

  // The caller's connection has ended: any dialog it is waiting on is closed.
  void ended() {
    ended_ = true;
    for (auto *chooser : choosers_) {
      chooser->stop();
    }
  }

private:
  // For an opening of an installed application, what the person approved of it, asking first if
  // they have not answered everything it declares; the opening then starts exactly the program
  // reviewed. kSuccess for anything else, which has nothing kept for it to approve. See
  // services/policy.md.
  base::Async<SystemCallError> approve(Opening &opening) {
    auto program = broker_.installedProgram(opening.name);
    if (program.empty()) {
      co_return SystemCallError::kSuccess;
    }
    Approval approval;
    if (auto status = co_await broker_.review(program, approval);
        status != SystemCallError::kSuccess) {
      if (status != SystemCallError::kCanceled) {
        base::logWarning("%s could not be opened, as what it may do was not approved: %ld.",
                         program.c_str(), static_cast<long>(status));
      }
      co_return status;
    }
    opening.name = std::move(program);
    opening.approval = std::move(approval);
    co_return SystemCallError::kSuccess;
  }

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
  std::vector<Chooser *> choosers_;
  bool ended_ = false;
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
    caller.server->onEnded([](void *connection) { static_cast<Connection *>(connection)->ended(); },
                           caller.connection.get());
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

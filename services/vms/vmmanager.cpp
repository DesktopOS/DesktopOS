/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   VmManager
 *   Desktop VM Manager
 **********************************************************/
#include "vmmanager.h"
#include "../loader/manifest.h"
#include "agent.h"
#include "commands.h"
#include "controllers.h"
#include "docker.h"
#include "guests.h"
#include "servers.h"
#include "volume.h"
#include <algorithm>
#include <applications/catalog.h>
#include <applications/identity.h>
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
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <filesystem.rpc.h>
#include <filesystem/format.h>
#include <filesystem/name.h>
#include <filesystem/view.h>
#include <filesystem/volume.h>
#include <limits.h>
#include <loader.rpc.h>
#include <map>
#include <memory>
#include <network/hosts.h>
#include <open.rpc.h>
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

// Starts a Linux guest's worker when a command is asked for, and gives it the guest, the files to
// start, and each command's session: the guest every command shares, an isolated one, or a Linux
// tool's. For the shared guest, it also opens Linux's applications for the Open service, serves the
// Linux user's home directory as a volume, and relays programs' connections to Docker's socket to
// the engine in Linux, each of which starts the guest too. See services/vms.md.
namespace desktop::vms::manager {
namespace {

// The name the namespace reaches the volume of Linux's files by, and its source there.
constexpr char kFileSystemService[] = "filesystem.linux";
constexpr char kHomeSource[] = "linux";

// The name programs reach Docker's engine by, which /dev/docker opens
// (services/local-sockets.md#service-sockets).
constexpr char kDockerService[] = "vms.docker";

// The name programs that are monitors themselves reach Guests by (services/vms.md#other-monitors).
constexpr char kGuestsService[] = "vms.guests";

// The scope Power opens the service with (`vms:power`), which may say the computer sleeps or
// stops.
constexpr std::string_view kPowerScope = "power";

// The scope the Open service opens the service with (`vms:open`), which may open Linux's
// applications and bring back its windows.
constexpr std::string_view kOpenScope = "open";

// How long the computer's stopping waits for the guests to be saved.
constexpr auto kSavingWait = std::chrono::seconds(60);

// How long what installed an environment is given to leave its guest, which then ends.
constexpr auto kLeavingWait = std::chrono::seconds(5);
constexpr auto kLeavingCheck = std::chrono::milliseconds(100);

// How long what runs the host's commands for a guest's applications has to ask for them.
constexpr auto kServingWait = std::chrono::seconds(10);

// The guest's memory: it starts with half the computer's, up to kStartMemory, and may grow to all
// but an eighth of it, each at least kLeastMemory. Its pages cost nothing until the guest touches
// them, and its worker lets it grow only as far as the computer can spare then (Machine::margin).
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

// Where the folder at `path` is, with the link at the root it may be named under, as a manifest
// names one in /Home, followed. A link further on is left, as a program may have made it since the
// person approved the folder, and a worker's view refuses what it leads to.
std::string fromRoot(const std::string &path) {
  auto end = path.find('/', 1);
  auto first = resolve(path.substr(0, end));
  return (first.empty() || (end == std::string::npos)) ? first : first + path.substr(end);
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

// The folders of fonts Linux's programs read, the person's first, as the host's font manager reads
// them: services/vms.md#fonts.
constexpr const char *kFontFolders[] = {"/User/Fonts", "/Desktop/Fonts"};

// Whether one of `folders` holds `path`.
bool holdsPath(const std::vector<std::pair<std::string, bool>> &folders, const std::string &path) {
  return std::ranges::any_of(
      folders, [&](const auto &folder) { return filesystem::view::holds(folder.first, path); });
}

class VmManager;
class Worker;

// A guest, whether or not it runs: what it is called and keeps, and the worker that is given its
// sessions while it does.
struct Guest {
  enum class Kind {
    // The one every command shares, with the volume of Linux's files, Docker and the launcher's
    // applications.
    kShared,
    // One of its own, which `linux --isolated` names. See services/vms.md#isolated-guests.
    kIsolated,
    // An installed bundle's that is a Linux tool. See services/vms.md#linux-tools.
    kTool,
    // One an environment is installed in, whose disk isolated guests' are copies of.
    kBase,
  };

  Guest(base::Executor &executor, Kind kind, std::string name, std::string application,
        std::string state)
      : kind(kind), name(std::move(name)), application(std::move(application)),
        state(std::move(state)), serving(executor), deciding(executor) {}

  Kind kind;
  std::string name;
  // Whom the person's answers are kept for, and whose its windows are.
  std::string application;
  // The folder its disk and its saved state are in.
  std::string state;
  // For a Linux tool's, what it uses, of what its manifest declares: what a person is asked about
  // where they approved it, and the rest.
  std::vector<std::string> uses;
  // And whether the person lets its programs run the host's commands.
  bool desktop = false;

  // Held while what runs the host's commands for its applications is found or started, and whether
  // that was started and has yet to ask for them (VmManager.serve).
  base::AsyncMutex serving;
  bool awaited = false;

  Worker *current = nullptr;

  // Why it last could not be had, and how many times it could not.
  SystemCallError failure = SystemCallError::kSuccess;
  uint64_t failures = 0;

  // Held while any guest but the shared one is made, started, ended or removed for a caller.
  base::AsyncMutex deciding;
};

// A font `system.appearance` names: its family and its size in logical units.
struct AppearanceFont {
  std::string family;
  uint32_t size = 0;
  bool operator==(const AppearanceFont &) const = default;
};

// How long a guest goes unused before it is paused and before it is saved, in milliseconds, 0 for
// never, as `system.linux` has them; whether the color scheme is a dark one; the time zone's name;
// the fonts of window text and terminal text; whether windows come back after a restart; and how
// many times they have changed.
struct Rules {
  uint64_t generation = 0;
  uint64_t pause = 0;
  uint64_t save = 0;
  bool dark = false;
  std::string zone;
  AppearanceFont ui;
  AppearanceFont monospace;
  bool restore = true;
};

// Answers a worker's wait for the rules with `rules`.
void setRules(::VmHost::RulesResults::Builder results, const Rules &rules) {
  results.setGeneration(rules.generation);
  results.setPause(rules.pause);
  results.setSave(rules.save);
  results.setDark(rules.dark);
  results.setZone(rules.zone);
  results.setRestore(rules.restore);
  auto fonts = results.initFonts();
  fonts.setUi(rules.ui.family);
  fonts.setUiSize(rules.ui.size);
  fonts.setMonospace(rules.monospace.family);
  fonts.setMonospaceSize(rules.monospace.size);
}

// A worker, from its start until it ends, and the sessions given to it.
class Worker final : public rpc::VmHost::Service {
public:
  Worker(VmManager &manager, Guest &owner) : owner(owner), manager_(manager) {}

  base::rpc::Handled start(StartContext context) override;
  base::rpc::Handled next(NextContext context) override;
  base::rpc::Handled stop(StopContext context) override;
  base::rpc::Handled rules(RulesContext context) override;
  base::rpc::Handled forward(ForwardContext context) override;
  base::rpc::Handled image(ImageContext context) override;
  base::rpc::Handled showing(ShowingContext context) override;
  base::rpc::Handled desktop(DesktopContext context) override;

  // Answers the worker's wait for the rules to change.
  void changed(const Rules &rules);

  // Gives the worker a session's channel, of `kind`; for a server's connection, the port it was
  // made to and whether over IPv6.
  void pass(base::Channel session, ::SessionKind kind, uint32_t port = 0, bool ipv6 = false);

  // The guest could not be had, for `status`: the worker is given no session.
  void fail(SystemCallError status);

  // The guest it runs.
  Guest &owner;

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

  // Whether Linux may reach the local network and the internet, or which hosts of the internet
  // otherwise, which the worker was given.
  bool local = false;
  bool internet = false;
  std::vector<std::string> hosts;

  // What the owner's `uses` were as it was launched.
  std::vector<std::string> uses;

  // Whether Linux may use game controllers, and the person was asked since the worker started and
  // did not say so; the registry's names of those it was given; whether a window of Linux's is
  // open; and whether VmManager::offerControllers is at work for it.
  bool controls = false;
  bool refused = false;
  std::vector<std::string> controllers;
  bool windows = false;
  bool offering = false;

  // How many commands of the host's Linux has asked for that nothing has been given yet.
  size_t commanding = 0;

  // The guest has been made; until then callers wait.
  bool started = false;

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
  // Whether the worker has said what became of Linux as it first starts, which it may once.
  bool imaged_ = false;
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
         uint64_t session, std::vector<uint64_t> launchers, bool remote)
      : session(session), remote(remote), manager_(manager), executor_(executor), allowed_(allowed),
        launchers_(std::move(launchers)), server_(executor, std::move(channel), *this) {
    server_.start();
  }

  base::rpc::Handled run(RunContext context) override;
  base::rpc::Handled guests(GuestsContext context) override;
  base::rpc::Handled sleeping(SleepingContext context) override;
  base::rpc::Handled stopping(StoppingContext context) override;
  base::rpc::Handled open(OpenContext context) override;
  base::rpc::Handled restore(RestoreContext context) override;
  base::rpc::Handled prepare(PrepareContext context) override;
  base::rpc::Handled isolated(IsolatedContext context) override;
  base::rpc::Handled remove(RemoveContext context) override;
  base::rpc::Handled serve(ServeContext context) override;

  // Whether the program has gone, or runs a command in `guest`; and the sessions of those that
  // launched it, as Provider.connect gives them.
  bool finished() {
    return server_.finished() && server_.idle() && (!commands_ || commands_->finished());
  }
  bool running(const Guest &guest) { return (ran_ == &guest) && !server_.finished(); }
  const std::vector<uint64_t> &launchers() const { return launchers_; }

  // Answers `run` for `guest`: with `desktop`, the program runs the commands of the host's that
  // programs in the guest ask for as `id`, or as nothing if `id` is 0.
  void answer(RunContext &context, SystemCallError status, const Guest *guest, uint32_t id);

  // Has the program run the commands that programs in `guest` ask for as `id`, and gives the
  // channel it takes them from, or none if there is no memory for it.
  base::Channel take(const Guest &guest, uint32_t id);

  // The program, as the Loader names it, and whether it belongs to a remote session, for which
  // nobody at the computer is asked anything.
  const uint64_t session;
  const bool remote;

  // What runs the commands that programs in `guest` ask for as `id`, or null.
  AllowedCommands *commands(const Guest &guest, uint32_t id) {
    return (running(guest) && commands_ && commands_->open() && (commands_->id == id))
               ? commands_.get()
               : nullptr;
  }

private:
  VmManager &manager_;
  base::Executor &executor_;
  Allowed allowed_;
  const Guest *ran_ = nullptr;
  std::unique_ptr<AllowedCommands> commands_;
  std::vector<uint64_t> launchers_;
  rpc::VmManager::Server server_;
};

class VmManager final {
public:
  using Service = rpc::VmManager::Service;

  explicit VmManager(base::Executor &executor)
      : executor_(executor),
        shared_(executor, Guest::Kind::kShared, "Linux", applications::kLinux, kLinuxState) {}

  // The rules, followed from the first asked for on.
  const Rules &rules();

  // What a caller asks. `run` and `runIsolated`, which is `run` for an isolated guest or a Linux
  // tool, tell `caller` the guest the command is given to.
  base::rpc::Handled run(Service::RunContext context, Caller &caller);
  base::rpc::Handled runIsolated(Service::RunContext context, Caller &caller);
  base::rpc::Handled guests(Service::GuestsContext context);
  base::rpc::Handled open(Service::OpenContext context);
  base::rpc::Handled restore(Service::RestoreContext context);
  base::rpc::Handled prepare(Service::PrepareContext context);
  base::rpc::Handled isolated(Service::IsolatedContext context);
  base::rpc::Handled remove(Service::RemoveContext context);
  base::rpc::Handled serve(Service::ServeContext context, Caller &caller);

  // Pauses each guest as the computer is about to sleep, or resumes each, one at a time.
  base::rpc::Handled sleep(Service::SleepingContext context);

  // Saves each guest as the computer is about to stop, and holds what would start one or give it a
  // session until told the computer goes on.
  base::rpc::Handled stop(Service::StoppingContext context);
  bool stoppingComputer() const { return stopping_; }

  // Serves a caller, which may do what `allowed` says.
  void connect(base::Channel channel, Allowed allowed, uint64_t session, bool remote,
               std::vector<uint64_t> launchers);

  // Lets `worker` bring a window forward, where a person is using a program that launched one
  // running a command in its guest, and says whether it may.
  base::Async<bool> forward(const Worker &worker);

  // Passes on a command of the host's that a program in the worker's guest asks for on `session`.
  void command(Worker &worker, base::Channel session) {
    executor_.spawn(passCommand(&worker, std::move(session)));
  }

  // Gives the worker's guest the computer's game controllers it does not have, where the person
  // lets its programs use them, who is asked while it has a window open.
  void offer(Worker &worker) { executor_.spawn(offerControllers(&worker)); }

  // The worker that is no longer the one to give sessions to.
  void retire(Worker &worker) {
    if (worker.owner.current == &worker) {
      worker.owner.current = nullptr;
    }
    changed_.notify();
  }

  // A worker has its guest: what waits for it goes on, it is offered the game controllers there
  // are, and for the shared one, the volume of Linux's files is there from now on, and so is what
  // waits to watch its directories.
  void guestStarted(Worker &worker);

  // A files session to the guest, started for it with `start` if it is not running; none if it
  // could not be had, or without `start`, if no guest is running.
  base::Async<std::shared_ptr<FilesLink>> openFiles(bool start);

  // Mounts the volume of Linux's files under /Volumes, once.
  base::Task attach();

  // Relays a program's connection to Docker's socket (docker.h).
  void docker(base::Channel client, bool remote);

  using Session = std::pair<SystemCallError, base::Channel>;

  // A session of `kind` to the shared guest, which is started for it if it is not running, the
  // person asked about the network first as for a command; or why there is none, as VmManager.run
  // says. For a server's connection, the port it was made to and whether over IPv6.
  base::Async<Session> openSession(::SessionKind kind, uint32_t port = 0, bool ipv6 = false,
                                   bool remote = false);

  // The volume, once made, and whether the namespace has it.
  filesystem::Volume *home() const { return home_.get(); }

  // Keeps `ports`, those a guest being saved has servers on; and listens on those kept, if that
  // guest is still saved.
  void keepPorts(const std::vector<uint32_t> &ports);
  void listenSaved();

private:
  // What is approved for a guest.
  struct Access {
    std::vector<std::pair<std::string, bool>> folders;
    bool local = false;
    bool internet = false;
    std::vector<std::string> hosts;
    bool controllers = false;

    bool reaches(const std::vector<std::string> &wanted) const {
      return reachesAll(internet, hosts, wanted);
    }
  };

  // Whether the internet, or failing that `given`, holds each of `wanted`.
  static bool reachesAll(bool internet, const std::vector<std::string> &given,
                         const std::vector<std::string> &wanted) {
    return internet || std::ranges::all_of(wanted, [&](const std::string &host) {
             return std::ranges::contains(given, host);
           });
  }

  // An isolated guest or a tool's with its disk made: why it could not be, the environment it has,
  // and whether that must first be installed.
  struct Made {
    SystemCallError status = SystemCallError::kSuccess;
    std::string environment;
    bool prepare = false;
  };

  // Connects loader_ to the Loader, unless it is.
  base::Async<SystemCallError> reachLoader();
  base::Async<SystemCallError> launch(Worker &worker);

  // Has the Loader know that the program `session`, which runs the host's commands for a guest, and
  // what it launches act on the guest's behalf. False, having said why, if it could not.
  base::Async<bool> actFor(uint64_t session, const Guest &guest);
  base::Async<bool> activate(uint64_t worker, std::vector<uint64_t> askers, bool behind = false);
  base::Async<SystemCallError> startApplication(base::Channel session,
                                                std::vector<std::string> arguments);
  Worker *makeWorker(Guest &guest);
  base::Async<bool> begin(Worker *started);
  base::Async<std::pair<SystemCallError, Worker *>> runningWorker(Guest &guest);
  base::Async<Session> sessionOf(Guest &guest, ::SessionKind kind, uint32_t port, bool ipv6);
  base::Async<SystemCallError> startSaved(Guest &guest);
  base::Async<Access> approved(const Guest &guest);
  base::Async<Access> policyAccess(const Guest &guest);
  base::Async<bool> share(Guest &guest, std::string folder, std::vector<std::string> hosts,
                          bool remote = false);
  base::Async<bool> allowed(const Guest &guest, std::string folder, bool network,
                            std::vector<std::string> hosts, bool remote);
  base::Async<bool> shareBound(std::string path, bool remote);
  base::Task passCommand(Worker *worker, base::Channel session);
  base::Task offerControllers(Worker *worker);
  base::Async<bool> mayControl(const Guest &guest);

  // Whether the person lets the applications of `guest` run the host's commands, and what runs
  // them, started if nothing does, or null.
  base::Async<bool> mayCommand(const Guest &guest);
  base::Async<AllowedCommands *> serverFor(Guest &guest);

  // What runs the commands that programs in `guest` ask for as `id`, which is not 0, or null.
  AllowedCommands *commandsOf(const Guest &guest, uint32_t id);

  Guest &isolatedGuest(const std::string &name);
  Guest &toolGuest(const std::string &bundle);
  Guest *guestNamed(const std::string &name);
  base::Async<SystemCallError> review(Guest &guest, const applications::LinuxTool &tool,
                                      bool remote = false);
  Guest &baseFor(const std::string &environment, const std::string &key);
  base::Async<Made> make(Guest &guest, std::string environment, bool prepared);
  base::Async<bool> finishBase(Guest &base);
  base::Async<bool> end(Guest &guest, bool keep);
  base::Async<bool> forgetAnswers(const Guest &guest);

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

  // The installed bundles, of which Linux tools are read.
  applications::Catalog catalog_;

  // The guest every command shares, and each isolated one, Linux tool's and environment's base
  // asked for since the service started, by name, by its bundle, in any case, and by
  // environmentKey.
  Guest shared_;
  std::map<std::string, std::unique_ptr<Guest>> isolated_;
  struct ByName {
    bool operator()(const std::string &left, const std::string &right) const {
      return filesystem::compareNames(left, right) < 0;
    }
  };
  std::map<std::string, std::unique_ptr<Guest>, ByName> tools_;
  std::map<std::string, std::unique_ptr<Guest>> bases_;

  // What the last program to run the host's commands for programs in Linux was named by.
  uint32_t named_ = 0;

  // Notified as each launch ends, which a folder shared meanwhile waits for; and as a worker has
  // its guest or no longer gives sessions.
  base::Waiters launched_{executor_};
  base::Waiters changed_{executor_};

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

  // Where the shared guest's servers listened, while it is saved.
  SavedServers servers_{executor_, [this](uint32_t port, bool ipv6) {
                          return openSession(::SessionKind::SERVER, port, ipv6);
                        }};

  // The computer's game controllers, followed once a guest that may have them starts.
  Controllers controllers_{executor_, [this] {
                             for (auto &worker : workers_) {
                               offer(*worker);
                             }
                           }};

  // `system.linux`, null if it could not be read, when the schema's defaults apply.
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> settingsWatcher_;
  // `system.appearance`, likewise, whose scheme is light.
  std::unique_ptr<settings::Store> appearance_;
  std::unique_ptr<settings::Watcher> appearanceWatcher_;
  std::unique_ptr<settings::Store> time_;
  std::unique_ptr<settings::Watcher> timeWatcher_;
  // `system.windows`, which says whether windows come back after a restart.
  std::unique_ptr<settings::Store> windows_;
  std::unique_ptr<settings::Watcher> windowsWatcher_;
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

// The font `appearance`, `system.appearance`, gives `key` of its `fonts`, or `fallback` where it
// cannot be read.
AppearanceFont fontOf(const settings::Store *appearance, const std::string &key,
                      AppearanceFont fallback) {
  const auto *family = appearance ? appearance->get("fonts." + key + ".family") : nullptr;
  const auto *size = appearance ? appearance->get("fonts." + key + ".size") : nullptr;
  if (family && family->isString() && !family->asString().empty()) {
    fallback.family = family->asString();
  }
  if (size && size->isInteger() && size->asInteger() > 0) {
    fallback.size = static_cast<uint32_t>(size->asInteger());
  }
  return fallback;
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

constexpr uint64_t kHashStart = 0xcbf29ce484222325;

// Mixes `size` bytes at `data` into `into`, an FNV-1a hash.
uint64_t mix(const void *data, size_t size, uint64_t into) {
  const auto *bytes = static_cast<const uint8_t *>(data);
  for (size_t index = 0; index < size; ++index) {
    into = (into ^ bytes[index]) * 0x100000001b3;
  }
  return into;
}

// Mixes the file at `path`, as its inode, length and time of its last change, into `into`. Not its
// volume's number, which may be another once the computer starts again.
uint64_t identify(const char *path, uint64_t into) {
  struct stat status = {};
  if (stat(path, &status) != 0) {
    return into;
  }
  uint64_t fields[] = {static_cast<uint64_t>(status.st_ino), static_cast<uint64_t>(status.st_size),
                       static_cast<uint64_t>(status.st_mtim.tv_sec),
                       static_cast<uint64_t>(status.st_mtim.tv_nsec)};
  return mix(fields, sizeof(fields), into);
}

// Mixes the contents of the worker's program into `into` the same way. Not its date, which every
// build of the system changes (building.md#the-system-volumes-dates). The program is on the sealed
// system volume, so it is read just once.
uint64_t identifyWorker(uint64_t into) {
  static const auto contents = [] {
    std::vector<uint8_t> bytes;
    int descriptor = open(kWorkerProgram, O_RDONLY | O_CLOEXEC);
    struct stat status = {};
    if ((descriptor >= 0) && (fstat(descriptor, &status) == 0)) {
      bytes.resize(static_cast<size_t>(status.st_size));
      size_t held = 0;
      while (held < bytes.size()) {
        auto count = read(descriptor, bytes.data() + held, bytes.size() - held);
        if (count <= 0) {
          break;
        }
        held += static_cast<size_t>(count);
      }
      bytes.resize(held);
    }
    if (descriptor >= 0) {
      close(descriptor);
    }
    return mix(bytes.data(), bytes.size(), kHashStart);
  }();
  return mix(&contents, sizeof(contents), into);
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
    status = base::guestCreate(base::systemHandle(), context.paramHandles.payer.handle(), 0, &guest,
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
  auto computer = static_cast<uint64_t>(std::max<long>(sysconf(_SC_PHYS_PAGES), 0)) * 4096;
  constexpr auto kAligned = ~uint64_t{(2 << 20) - 1};
  auto most = std::max(computer - computer / 8, kLeastMemory) & kAligned;
  auto bytes = std::min(std::max(computer / 2, kLeastMemory), kStartMemory) & kAligned;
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
  auto reached = results.initHosts(static_cast<unsigned>(hosts.size()));
  for (unsigned index = 0; index < reached.size(); ++index) {
    reached.set(index, hosts[index].c_str());
  }
  results.setState(owner.state.c_str());
  results.setIsolated(owner.kind != Guest::Kind::kShared);
  results.setComponent(identifyWorker(identify(kLinuxImage, identify(kLinuxKernel, kHashStart))));
  context.reply();

  started = true;
  manager_.guestStarted(*this);
  co_return;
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
  owner.failure = status;
  ++owner.failures;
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
                 ((context.params().getReceived() == given_) && queued_.empty());
  if (granted) {
    queued_.clear();
    ending = true;
    for (auto port : context.params().getPorts()) {
      ports.push_back(port);
    }
    if (owner.kind == Guest::Kind::kShared) {
      manager_.keepPorts(ports);
    }
    asking_.reset();
    manager_.retire(*this);
  }
  context.results().setGranted(granted);
  context.reply();
  co_return;
}

base::rpc::Handled Worker::image(ImageContext context) {
  if (!given_ && !imaged_) {
    imaged_ = true;
    auto image = std::string(kImageFolder) + kImageStateName;
    auto done = context.params().getSaved()
                    ? rename((owner.state + kImageStateName).c_str(), image.c_str())
                    : unlink(image.c_str());
    if (done != 0) {
      base::logWarning("%s could not be %s (%s).", image.c_str(),
                       context.params().getSaved() ? "kept" : "removed", strerror(errno));
    }
  }
  context.reply();
  co_return;
}

base::rpc::Handled Caller::run(RunContext context) {
  return context.params().getGuest().size() ? manager_.runIsolated(std::move(context), *this)
                                            : manager_.run(std::move(context), *this);
}

base::rpc::Handled Caller::serve(ServeContext context) {
  return manager_.serve(std::move(context), *this);
}

base::Channel Caller::take(const Guest &guest, uint32_t id) {
  try {
    auto pair = base::Channel::create();
    commands_ = std::make_unique<AllowedCommands>(executor_, std::move(pair.first), id);
    ran_ = &guest;
    return std::move(pair.second);
  } catch (const std::exception &) {
    return base::Channel();
  }
}

void Caller::answer(RunContext &context, SystemCallError status, const Guest *guest, uint32_t id) {
  if (guest) {
    ran_ = guest;
  }
  if (id && (status == SystemCallError::kSuccess)) {
    if (auto commands = take(*guest, id); commands.valid()) {
      context.handles.commands = std::move(commands);
      context.results().setAllowed(id);
    } else {
      status = SystemCallError::kNoMemory;
      context.handles.session = base::Channel();
    }
  }
  context.results().setStatus(static_cast<int64_t>(status));
  context.reply();
}

base::rpc::Handled Caller::prepare(PrepareContext context) {
  return manager_.prepare(std::move(context));
}

base::rpc::Handled Caller::isolated(IsolatedContext context) {
  return manager_.isolated(std::move(context));
}

base::rpc::Handled Caller::remove(RemoveContext context) {
  return manager_.remove(std::move(context));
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

base::rpc::Handled Caller::restore(RestoreContext context) {
  if (!allowed_.open) {
    context.fail(SystemCallError::kAccessDenied);
    return {};
  }
  return manager_.restore(std::move(context));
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

void VmManager::connect(base::Channel channel, Allowed allowed, uint64_t session, bool remote,
                        std::vector<uint64_t> launchers) {
  std::erase_if(callers_, [](const std::unique_ptr<Caller> &caller) { return caller->finished(); });
  callers_.push_back(std::make_unique<Caller>(*this, executor_, std::move(channel), allowed,
                                              session, std::move(launchers), remote));
}

base::Async<bool> VmManager::forward(const Worker &worker) {
  // The nearest first, as the terminal a command was typed in launched the shell that ran it.
  std::vector<uint64_t> askers;
  for (auto &caller : callers_) {
    if (caller->running(worker.owner)) {
      for (auto launcher : caller->launchers()) {
        if (std::ranges::find(askers, launcher) == askers.end()) {
          askers.push_back(launcher);
        }
      }
    }
  }
  co_return co_await activate(worker.session, std::move(askers));
}

// Lets `worker` bring a window forward, or open one that takes the focus, for the first of
// `askers` that a person is using, and says whether it may; or with `behind`, has it open windows
// in the workspace lent to one of them.
base::Async<bool> VmManager::activate(uint64_t worker, std::vector<uint64_t> askers, bool behind) {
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
    request.setBehind(behind);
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
  context.results().setAllowed(co_await manager_.forward(*this));
  context.reply();
  co_return;
}

base::rpc::Handled Worker::showing(ShowingContext context) {
  windows = context.params().getOpen();
  context.reply();
  if (windows) {
    manager_.offer(*this);
  }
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
    auto request = guest.saveRequest();
    request.setStopping(true);
    request.setKeep(true);
    (void)co_await request.send();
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
  setRules(context.results(), rules);
  context.reply();
  co_return;
}

void Worker::changed(const Rules &rules) {
  if (!waitingForRules_) {
    return;
  }
  setRules(waitingForRules_->results(), rules);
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
    for (const auto *key : {"scheme", "schemes", "fonts"}) {
      appearance_->subscribe(key, [this](std::string_view, const settings::Value *,
                                         const settings::Value *) { readRules(); });
    }
    appearanceWatcher_ = std::make_unique<settings::Watcher>(
        executor_, *appearance_, settings::Roots{}, "system.appearance",
        [](const settings::Diagnostic &error) {
          base::logWarning("The appearance settings were not applied: %s.", error.format().c_str());
        });
  }
  windows_ = settings::domain::open({}, "system.windows", error);
  if (windows_) {
    windows_->subscribe("restore", [this](std::string_view, const settings::Value *,
                                          const settings::Value *) { readRules(); });
    windowsWatcher_ = std::make_unique<settings::Watcher>(
        executor_, *windows_, settings::Roots{}, "system.windows",
        [](const settings::Diagnostic &error) {
          base::logWarning("The window settings were not applied: %s.", error.format().c_str());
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
  Rules read = {rules_.generation + 1,
                milliseconds("pauseAfter", 1000, 30),
                milliseconds("saveAfter", 60000, 5),
                isDark(appearance_.get()),
                "UTC",
                fontOf(appearance_.get(), "ui", {"Noto Sans", 13}),
                fontOf(appearance_.get(), "monospace", {"JetBrainsMono Nerd Font Mono", 13})};
  const auto *zone = time_ ? time_->get("zone") : nullptr;
  if (zone && zone->isString()) {
    read.zone = zone->asString();
  }
  const auto *restore = windows_ ? windows_->get("restore") : nullptr;
  read.restore = !restore || !restore->isBoolean() || restore->asBoolean();
  if (rules_.generation && (read.pause == rules_.pause) && (read.save == rules_.save) &&
      (read.dark == rules_.dark) && (read.zone == rules_.zone) && (read.ui == rules_.ui) &&
      (read.monospace == rules_.monospace) && (read.restore == rules_.restore)) {
    return;
  }
  rules_ = read;
  for (auto &worker : workers_) {
    worker->changed(rules_);
  }
}

base::rpc::Handled VmManager::run(Service::RunContext context, Caller &caller) {
  auto answer = [&](SystemCallError status) { caller.answer(context, status, nullptr, 0); };
  if (access(kLinuxKernel, F_OK) || access(kLinuxImage, F_OK)) {
    answer(SystemCallError::kNotFound);
    co_return;
  }
  (void)co_await holdWhileStopping();
  context.results().setEnvironment(context.params().getEnvironment());
  auto directory = co_await find(context.params().getDirectory().cStr());
  if (co_await share(shared_, directory.share, {}, caller.remote) || directory.linux) {
    context.results().setDirectory(directory.path.c_str());
  }
  auto acts = context.params().getDesktop() && co_await actFor(caller.session, shared_);
  auto [status, session] = co_await sessionOf(shared_, ::SessionKind::COMMAND, 0, false);
  context.handles.session = std::move(session);
  caller.answer(context, status, &shared_, acts ? ++named_ : 0);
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
                   .text({})
                   .u32(0)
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
  auto behind = params.getBehind();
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
    if (!place.linux && !co_await share(shared_, place.share, {}, params.getRemote())) {
      answer(SystemCallError::kCanceled);
      co_return;
    }
    arguments.push_back(std::move(place.path));
  }
  auto [status, session] = co_await openSession(::SessionKind::COMMAND);
  if (status == SystemCallError::kSuccess) {
    if (shared_.current && asker) {
      (void)co_await activate(shared_.current->session, {asker}, behind);
    }
    status = co_await startApplication(std::move(session), std::move(arguments));
  }
  answer(status);
  co_return;
}

// Starts `guest`, unless it is running, to come back to a window it was saved with. An isolated
// guest or a tool's has nothing to come back with unless it was saved.
base::Async<SystemCallError> VmManager::startSaved(Guest &guest) {
  if (guest.kind == Guest::Kind::kShared) {
    if (!guest.current) {
      (void)co_await share(guest, {}, {});
    }
    co_return (co_await runningWorker(guest)).first;
  }
  auto deciding = co_await guest.deciding.lock();
  if (!guest.current && (access((guest.state + kGuestStateName).c_str(), F_OK) != 0)) {
    co_return SystemCallError::kNotFound;
  }
  if (guest.kind == Guest::Kind::kTool) {
    auto tool = catalog_.readLinuxTool(guest.application);
    if (!tool) {
      co_return SystemCallError::kNotFound;
    }
    guest.name = tool->program;
    guest.application = tool->path;
    if (auto status = co_await review(guest, *tool); status != SystemCallError::kSuccess) {
      co_return status;
    }
  }
  if (!guest.current) {
    (void)co_await share(guest, {}, {});
  }
  co_return (co_await runningWorker(guest)).first;
}

base::rpc::Handled VmManager::restore(Service::RestoreContext context) {
  auto params = context.params();
  std::string name = params.getGuest().cStr();
  std::string application = params.getApplication().cStr();
  auto answer = [&](SystemCallError status) {
    context.results().setStatus(static_cast<int64_t>(status));
    context.reply();
  };
  if (access(kLinuxKernel, F_OK) || access(kLinuxImage, F_OK)) {
    answer(SystemCallError::kNotFound);
    co_return;
  }
  auto *guest = name.empty() ? &shared_ : guestNamed(name);
  if (!guest) {
    answer(SystemCallError::kInvalid);
    co_return;
  }
  (void)co_await holdWhileStopping();
  if (auto status = co_await startSaved(*guest); status != SystemCallError::kSuccess) {
    answer(status);
    co_return;
  }
  // Only the shared guest's applications can be opened afresh.
  if (guest != &shared_) {
    application.clear();
  }
  if (auto client = guest->current ? guest->current->guest : nullptr) {
    rpc::VmGuest::Client asked(*client);
    auto request = asked.returnsRequest();
    request.setWindow(params.getWindow());
    request.setApplication(application.c_str());
    auto returned = co_await request.send();
    if (returned.ok() && returned.results().getOpen()) {
      answer(SystemCallError::kSuccess);
      co_return;
    }
  }
  if (application.empty()) {
    answer(SystemCallError::kNotFound);
    co_return;
  }
  auto [status, session] = co_await openSession(::SessionKind::COMMAND);
  if (status == SystemCallError::kSuccess) {
    status = co_await startApplication(std::move(session), {application});
  }
  answer(status);
  co_return;
}

Worker *VmManager::makeWorker(Guest &guest) {
  // The guest resumes in it, and listens again where it did.
  if (guest.kind == Guest::Kind::kShared) {
    servers_.close();
  }
  auto worker = std::make_unique<Worker>(*this, guest);
  auto *made = worker.get();
  workers_.push_back(std::move(worker));
  guest.current = made;
  return made;
}

// Launches a worker makeWorker() made. If it cannot be, what waits for its guest is answered, and
// it is forgotten.
base::Async<bool> VmManager::begin(Worker *started) {
  // A worker that has agreed to end may still be saving the guest, which this one resumes.
  while (std::ranges::any_of(workers_, [&](const auto &each) {
    return (each.get() != started) && (&each->owner == &started->owner) && each->ending &&
           !each->exited;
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
    if (!shared_.current) {
      if (!start || !co_await begin(makeWorker(shared_))) {
        co_return nullptr;
      }
    }
    auto *worker = shared_.current;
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

void VmManager::docker(base::Channel client, bool remote) {
  auto relay = std::make_shared<DockerRelay>(
      executor_, std::move(client),
      [this, remote] { return openSession(::SessionKind::DOCKER, 0, false, remote); },
      [this, remote](std::string path) { return shareBound(std::move(path), remote); });
  relay->start();
}

base::Async<VmManager::Session> VmManager::openSession(::SessionKind kind, uint32_t port, bool ipv6,
                                                       bool remote) {
  if (access(kLinuxKernel, F_OK) || access(kLinuxImage, F_OK)) {
    co_return Session{SystemCallError::kNotFound, base::Channel()};
  }
  (void)co_await holdWhileStopping();
  if (!shared_.current) {
    (void)co_await share(shared_, {}, {}, remote);
  }
  co_return co_await sessionOf(shared_, kind, port, ipv6);
}

// The worker of `guest`, which is started if it is not running, once it has the guest, or why there
// is none.
base::Async<std::pair<SystemCallError, Worker *>> VmManager::runningWorker(Guest &guest) {
  using Found = std::pair<SystemCallError, Worker *>;
  // Twice, for a guest that was stopping as it was asked.
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto failures = guest.failures;
    if (!guest.current && !co_await begin(makeWorker(guest))) {
      co_return Found{SystemCallError::kUnexpected, nullptr};
    }
    auto *worker = guest.current;
    while (worker && held(worker) && !worker->started && !worker->ending) {
      co_await changed_;
    }
    if (!worker || !held(worker) || worker->ending) {
      if (guest.failures != failures) {
        co_return Found{guest.failure, nullptr};
      }
      continue;
    }
    co_return Found{SystemCallError::kSuccess, worker};
  }
  co_return Found{SystemCallError::kUnexpected, nullptr};
}

// A session of `kind` to `guest`, which is started for it if it is not running.
base::Async<VmManager::Session> VmManager::sessionOf(Guest &guest, ::SessionKind kind,
                                                     uint32_t port, bool ipv6) {
  (void)co_await holdWhileStopping();
  auto [status, worker] = co_await runningWorker(guest);
  if (status != SystemCallError::kSuccess) {
    co_return Session{status, base::Channel()};
  }
  base::ChannelPair pair;
  try {
    pair = base::Channel::create();
  } catch (const std::exception &) {
    co_return Session{SystemCallError::kNoMemory, base::Channel()};
  }
  worker->pass(std::move(pair.first), kind, port, ipv6);
  co_return Session{SystemCallError::kSuccess, std::move(pair.second)};
}

Guest &VmManager::isolatedGuest(const std::string &name) {
  auto &guest = isolated_[name];
  if (!guest) {
    guest = std::make_unique<Guest>(executor_, Guest::Kind::kIsolated, name,
                                    std::string(applications::kIsolatedLinux) + name,
                                    std::string(kIsolatedFolder) + '/' + name);
  }
  return *guest;
}

Guest &VmManager::toolGuest(const std::string &bundle) {
  auto &guest = tools_[bundle];
  if (!guest) {
    guest = std::make_unique<Guest>(executor_, Guest::Kind::kTool, bundle, toolProgram(bundle),
                                    std::string(kToolsFolder) + '/' + bundle);
  }
  return *guest;
}

// The isolated guest `name`, or the Linux tool's whose program it is, or null for neither's name.
Guest *VmManager::guestNamed(const std::string &name) {
  if (applications::isGuestName(name)) {
    return &isolatedGuest(name);
  }
  auto bundle = toolBundle(name);
  return bundle.empty() ? nullptr : &toolGuest(bundle);
}

// Gives `guest` what `tool` declares that needs no answer and what the person approved of the rest,
// asking them first where they have not answered all of it or the bundle changed.
base::Async<SystemCallError> VmManager::review(Guest &guest, const applications::LinuxTool &tool,
                                               bool remote) {
  auto opened = co_await base::openService(executor_, "policy");
  if (!opened.ok()) {
    co_return opened.status();
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Policy::kInterfaceId);
  transport.start();
  rpc::Policy::Client policy(transport);
  auto request = policy.reviewRequest();
  request.setProgram(tool.path.c_str());
  request.setRemote(remote);
  auto answer = co_await request.send();
  transport.stop();
  if (!answer.ok()) {
    if ((answer.status() != SystemCallError::kCanceled) &&
        (answer.status() != SystemCallError::kRemote)) {
      base::logWarning("What %s may use could not be asked (%d).", guest.name.c_str(),
                       static_cast<int>(answer.status()));
    }
    co_return answer.status();
  }
  std::vector<std::string> approved;
  for (auto use : answer.results().getApproval().getUses()) {
    approved.emplace_back(use.cStr());
  }
  guest.desktop =
      !tool.desktop.empty() && std::ranges::contains(approved, std::string(loader::kInspectUse));
  guest.uses = tool.uses;
  // Of what a Linux tool may declare (loader::checkLinuxTool), a sheet asks about the network and
  // interrupting.
  std::erase_if(guest.uses, [&](const std::string &use) {
    return (use.starts_with("network:") || (use == "windows:interrupt")) &&
           !std::ranges::contains(approved, use);
  });
  co_return SystemCallError::kSuccess;
}

// The guest `environment` is installed in, whose environmentKey is `key`. It asks the person
// nothing, so nothing is kept for it.
Guest &VmManager::baseFor(const std::string &environment, const std::string &key) {
  auto &base = bases_[key];
  if (!base) {
    base = std::make_unique<Guest>(executor_, Guest::Kind::kBase, environment, applications::kLinux,
                                   std::string(kBasesFolder) + '/' + key);
  }
  return *base;
}

// Gives `guest` the disk it starts with, unless it has one: a copy of the one `environment` is
// installed on, or for Linux's own, none, so that its worker makes one. `prepared` says the caller
// just had it installed. See services/vms.md#isolated-guests.
base::Async<VmManager::Made> VmManager::make(Guest &guest, std::string environment, bool prepared) {
  auto record = guest.state + '/' + kEnvironmentName;
  if (auto has = readLine(record); !has.empty()) {
    auto same = environment.empty() || (environment == has);
    co_return Made{same ? SystemCallError::kSuccess : SystemCallError::kExists, has};
  }
  Made made{.environment = environment.empty() ? agent::kDefaultEnvironment : environment};
  auto key = environmentKey(made.environment);
  if (key.empty()) {
    made.status = SystemCallError::kInvalid;
    co_return made;
  }
  auto system = made.environment == agent::kSystemEnvironment;
  auto &base = baseFor(made.environment, key);
  auto image = base.state + '/' + kBaseName;
  if (!system) {
    auto held = co_await base.deciding.lock();
    if (access(image.c_str(), F_OK) != 0) {
      made.prepare = !prepared || !co_await finishBase(base);
    }
    if (made.prepare) {
      co_return made;
    }
  }
  auto error =
      co_await apart([folder = guest.state, image, record, system, name = made.environment] {
        // What a guest that was not finished left is replaced.
        auto done = makeFolders({"/User/State", kServiceState, folder.substr(0, folder.rfind('/')),
                                 folder}) &&
                    (system || cloneFile(image, folder + kDiskName)) && writeLine(record, name);
        return done ? 0 : errno;
      });
  if (error) {
    base::logError("The files of %s could not be made in %s (%s).", guest.name.c_str(),
                   guest.state.c_str(), strerror(error));
    made.status = SystemCallError::kAccessDenied;
  }
  co_return made;
}

// Ends the guest an environment was just installed in, and keeps its disk as the one isolated
// guests' are copies of. False if there is none.
base::Async<bool> VmManager::finishBase(Guest &base) {
  // What installed it may not have let go of its session yet.
  auto deadline = std::chrono::steady_clock::now() + kLeavingWait;
  while (!co_await end(base, false)) {
    if (std::chrono::steady_clock::now() >= deadline) {
      base::logWarning("%s is still being installed.", base.name.c_str());
      co_return false;
    }
    auto timer = base::Timer::create();
    timer.setAfter(kLeavingCheck);
    co_await base::Awaitable(executor_, timer.handle());
  }
  (void)unlink((base.state + kGuestStateName).c_str());
  if (rename((base.state + kDiskName).c_str(), (base.state + '/' + kBaseName).c_str()) != 0) {
    base::logError("%s could not be kept for isolated guests (%s).", base.name.c_str(),
                   strerror(errno));
    co_return false;
  }
  base::logInfo("%s is installed for isolated guests.", base.name.c_str());
  co_return true;
}

// Has the guest's worker end, if it has one, saving the guest if `keep` says so. False, leaving it
// running, while something in it is in use. The caller holds `deciding`, so that no session is
// given to it meanwhile.
base::Async<bool> VmManager::end(Guest &guest, bool keep) {
  auto *worker = guest.current;
  while (worker && held(worker) && !worker->started && !worker->ending) {
    co_await changed_;
  }
  if (worker && held(worker) && !worker->ending) {
    auto client = worker->guest;
    rpc::VmGuest::Client asked(*client);
    auto request = asked.saveRequest();
    request.setStopping(false);
    request.setKeep(keep);
    auto answer = co_await request.send();
    if (answer.ok() && !answer.results().getEnding()) {
      co_return false;
    }
  }
  while (std::ranges::any_of(workers_, [&](const auto &each) {
    return (&each->owner == &guest) && each->process.valid() && !each->exited;
  })) {
    co_await changed_;
  }
  co_return true;
}

base::rpc::Handled VmManager::runIsolated(Service::RunContext context, Caller &caller) {
  auto params = context.params();
  std::string name = params.getGuest().cStr();
  std::vector<std::string> hosts;
  for (auto host : params.getHosts()) {
    hosts.emplace_back(host.cStr());
  }
  auto answer = [&](SystemCallError status) { caller.answer(context, status, nullptr, 0); };
  auto *named = guestNamed(name);
  std::string environment = params.getEnvironment().cStr();
  std::optional<applications::LinuxTool> tool;
  if (named && (named->kind == Guest::Kind::kTool)) {
    tool = catalog_.readLinuxTool(name);
    if (tool) {
      // As it is spelled now, which the person's answers are kept for.
      named->name = tool->program;
      named->application = tool->path;
    }
  }
  if (!named || !std::ranges::all_of(hosts, network::isHost) ||
      ((named->kind == Guest::Kind::kTool) && (!tool || !environment.empty() || !hosts.empty()))) {
    answer(SystemCallError::kInvalid);
    co_return;
  }
  if (access(kLinuxKernel, F_OK) || access(kLinuxImage, F_OK)) {
    answer(SystemCallError::kNotFound);
    co_return;
  }
  (void)co_await holdWhileStopping();
  auto &guest = *named;
  auto deciding = co_await guest.deciding.lock();
  if (tool) {
    if (auto status = co_await review(guest, *tool, caller.remote);
        status != SystemCallError::kSuccess) {
      answer(status);
      co_return;
    }
    environment = tool->image;
    auto command = context.results().initCommand(static_cast<unsigned>(tool->command.size()));
    for (unsigned index = 0; index < command.size(); ++index) {
      command.set(index, tool->command[index].c_str());
    }
  }
  auto made = co_await make(guest, environment, params.getPrepared());
  context.results().setEnvironment(made.environment.c_str());
  context.results().setPrepare(made.prepare);
  if (made.prepare || (made.status != SystemCallError::kSuccess)) {
    answer(made.status);
    co_return;
  }

  // Neither the shared guest's files nor the whole home directory are asked about.
  auto directory = co_await find(params.getDirectory().cStr());
  if (directory.linux || filesystem::view::holds(directory.share, kHome)) {
    directory.share.clear();
  }
  if (co_await share(guest, directory.share, hosts, caller.remote)) {
    context.results().setDirectory(directory.path.c_str());
  }
  // A guest keeps the network it started with, so one given more starts again as it was.
  if (guest.current && !hosts.empty() &&
      !reachesAll(guest.current->internet, guest.current->hosts, hosts)) {
    auto access = co_await approved(guest);
    auto more = std::ranges::any_of(hosts, [&](const std::string &host) {
      return access.reaches({host}) && guest.current &&
             !reachesAll(guest.current->internet, guest.current->hosts, {host});
    });
    if (more && !co_await end(guest, true)) {
      answer(SystemCallError::kBusy);
      co_return;
    }
  }
  // As does a tool approved otherwise since, once nothing in it is in use.
  if (guest.current && (guest.current->uses != guest.uses)) {
    (void)co_await end(guest, true);
  }
  auto acts =
      (tool ? guest.desktop : params.getDesktop()) && co_await actFor(caller.session, guest);
  if (tool && acts) {
    context.results().setProfile(tool->desktop.c_str());
  }
  auto [status, session] = co_await sessionOf(guest, ::SessionKind::COMMAND, 0, false);
  context.handles.session = std::move(session);
  caller.answer(context, status, &guest, acts ? ++named_ : 0);
  co_return;
}

base::rpc::Handled VmManager::prepare(Service::PrepareContext context) {
  std::string environment = context.params().getEnvironment().cStr();
  auto answer = [&](SystemCallError status) {
    context.results().setStatus(static_cast<int64_t>(status));
    context.reply();
  };
  auto key = environmentKey(environment);
  if (key.empty() || (environment == agent::kSystemEnvironment)) {
    answer(SystemCallError::kInvalid);
    co_return;
  }
  if (access(kLinuxKernel, F_OK) || access(kLinuxImage, F_OK)) {
    answer(SystemCallError::kNotFound);
    co_return;
  }
  (void)co_await holdWhileStopping();
  auto &base = baseFor(environment, key);
  auto deciding = co_await base.deciding.lock();
  if (!makeFolders({"/User/State", kServiceState, kBasesFolder, base.state})) {
    base::logError("%s could not be made (%s).", base.state.c_str(), strerror(errno));
    answer(SystemCallError::kAccessDenied);
    co_return;
  }
  auto [status, session] = co_await sessionOf(base, ::SessionKind::COMMAND, 0, false);
  context.handles.session = std::move(session);
  answer(status);
  co_return;
}

base::rpc::Handled VmManager::isolated(Service::IsolatedContext context) {
  std::vector<std::pair<std::string, std::string>> found;
  for (const auto *kept : {kIsolatedFolder, kToolsFolder}) {
    auto *folder = opendir(kept);
    while (auto *entry = folder ? readdir(folder) : nullptr) {
      std::string name = entry->d_name;
      auto record = std::string(kept) + '/' + name + '/' + kEnvironmentName;
      auto environment = readLine(record);
      if (kept == kToolsFolder) {
        name = toolProgram(name);
      }
      if (!environment.empty() && guestNamed(name)) {
        found.emplace_back(std::move(name), std::move(environment));
      }
    }
    if (folder) {
      closedir(folder);
    }
  }
  std::ranges::sort(found);
  auto list = context.results().initGuests(static_cast<unsigned>(found.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    list[index].setName(found[index].first.c_str());
    list[index].setEnvironment(found[index].second.c_str());
    list[index].setRunning(guestNamed(found[index].first)->current);
  }
  context.reply();
  co_return;
}

base::rpc::Handled VmManager::remove(Service::RemoveContext context) {
  std::string name = context.params().getGuest().cStr();
  auto answer = [&](SystemCallError status) {
    context.results().setStatus(static_cast<int64_t>(status));
    context.reply();
  };
  auto *named = guestNamed(name);
  if (!named) {
    answer(SystemCallError::kNotFound);
    co_return;
  }
  auto &guest = *named;
  auto deciding = co_await guest.deciding.lock();
  auto record = guest.state + '/' + kEnvironmentName;
  if (access(record.c_str(), F_OK) != 0) {
    answer(SystemCallError::kNotFound);
    co_return;
  }
  if (!co_await end(guest, false)) {
    answer(SystemCallError::kBusy);
    co_return;
  }
  // Its answers first, so that a guest made again with its name is never given them.
  if ((guest.kind == Guest::Kind::kIsolated) && !co_await forgetAnswers(guest)) {
    answer(SystemCallError::kUnexpected);
    co_return;
  }
  // The record before the rest, as what is left without it is no guest.
  auto error = co_await apart([folder = guest.state, record] {
    auto failed = (unlink(record.c_str()) == 0) ? 0 : errno;
    for (const auto *file : {kDiskName, kGuestStateName, kImageStateName}) {
      for (const auto *suffix : {"", ".new"}) {
        if ((unlink((folder + file + suffix).c_str()) != 0) && (errno != ENOENT)) {
          failed = errno;
        }
      }
    }
    return (rmdir(folder.c_str()) == 0) ? failed : errno;
  });
  if (error) {
    base::logError("%s could not be deleted (%s).", guest.state.c_str(), strerror(error));
  }
  answer(error ? SystemCallError::kAccessDenied : SystemCallError::kSuccess);
  co_return;
}

// Has the Policy service forget what a person answered about `guest`.
base::Async<bool> VmManager::forgetAnswers(const Guest &guest) {
  auto opened = co_await base::openService(executor_, "policy");
  if (!opened.ok()) {
    base::logError("The answers about %s could not be forgotten (%d).", guest.name.c_str(),
                   static_cast<int>(opened.status()));
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Policy::kInterfaceId);
  transport.start();
  rpc::Policy::Client policy(transport);
  auto request = policy.forgetGuestRequest();
  request.setGuest(guest.application.c_str());
  auto answer = co_await request.send();
  transport.stop();
  co_return answer.ok();
}

// Shares the folder holding `path`, which a container or volume binds and names the host's, as a
// command's folder is shared: the folder the nearest directory there that exists is in, since the
// engine makes the rest in Linux. See services/vms.md#docker.
base::Async<bool> VmManager::shareBound(std::string path, bool remote) {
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
  co_return co_await share(shared_, place.share, {}, remote);
}

void VmManager::guestStarted(Worker &worker) {
  changed_.notify();
  offer(worker);
  if (worker.owner.kind != Guest::Kind::kShared) {
    return;
  }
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
  struct Asking {
    uint64_t process;
    std::string name;
    std::shared_ptr<base::rpc::Client> client;
    std::unique_ptr<capnp::MallocMessageBuilder> answer;
  };
  std::vector<Asking> asked;
  for (auto &worker : workers_) {
    if (worker->started && !worker->ending && worker->guest && !worker->guest->finished()) {
      asked.push_back({worker->process.id(), worker->owner.name, worker->guest, nullptr});
    }
  }
  auto processes = context.params().getProcesses();
  for (auto &each : asked) {
    rpc::VmGuest::Client guest(*each.client);
    auto request = guest.statusRequest();
    request.setProcesses(processes);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      continue;
    }
    each.answer = std::make_unique<capnp::MallocMessageBuilder>();
    each.answer->setRoot(answer.results().getGuest());
  }
  std::erase_if(asked, [](const Asking &each) { return !each.answer; });
  auto list = context.results().initGuests(static_cast<unsigned>(asked.size()));
  for (unsigned i = 0; i < asked.size(); i++) {
    list.setWithCaveats(i, asked[i].answer->getRoot<::GuestInfo>().asReader());
    list[i].setProcess(asked[i].process);
    list[i].setName(asked[i].name.c_str());
  }
  context.reply();
  co_return;
}

base::Async<SystemCallError> VmManager::reachLoader() {
  if (!loader_ || loader_->finished()) {
    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok()) {
      co_return opened.status();
    }
    loader_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                  rpc::Loader::kInterfaceId);
    loader_->start();
  }
  co_return SystemCallError::kSuccess;
}

base::Async<bool> VmManager::actFor(uint64_t session, const Guest &guest) {
  auto status = co_await reachLoader();
  if (status == SystemCallError::kSuccess) {
    rpc::Loader::Client loader(*loader_);
    auto acting = loader.actForRequest();
    acting.setSession(session);
    acting.setLinux(guest.application.c_str());
    status = (co_await acting.send()).status();
  }
  if (status != SystemCallError::kSuccess) {
    base::logWarning("%s has none of the host's commands: what runs them could not be named (%d).",
                     guest.name.c_str(), static_cast<int>(status));
  }
  co_return status == SystemCallError::kSuccess;
}

base::Async<SystemCallError> VmManager::launch(Worker &worker) {
  if (auto status = co_await reachLoader(); status != SystemCallError::kSuccess) {
    co_return status;
  }
  base::ChannelPair pair, status;
  try {
    pair = base::Channel::create();
    status = base::Channel::create();
  } catch (const std::exception &) {
    co_return SystemCallError::kNoMemory;
  }
  // The log, the channels, what the guest keeps, the folders shared with it, the network it may
  // reach, listeners for its servers, the GPU, whose driver is told the worker's contexts are a
  // virtual machine's (drivers/gpu.md), and what the windows of Linux's programs need
  // (services/vms/bridge.md): no other files and no other services. Without the user volume there
  // is nothing to keep, and the guest starts without its disk.
  auto &guest = worker.owner;
  auto shared = guest.kind == Guest::Kind::kShared;
  auto state = makeFolders({"/User/State", kServiceState, kImageFolder, guest.state});
  if (!state) {
    base::logWarning("%s will keep nothing: its files could not be made (%s).", guest.name.c_str(),
                     strerror(errno));
  }
  auto kept = co_await approved(guest);
  worker.folders = std::move(kept.folders);
  worker.local = kept.local;
  worker.internet = kept.internet;
  worker.hosts = std::move(kept.hosts);
  worker.controls = kept.controllers;
  worker.uses = guest.uses;
  worker.home = shared ? homePath_ : std::string();
  auto granted = static_cast<unsigned>(worker.folders.size()) + 2 + (state ? 2 : 0) +
                 (worker.home.empty() ? 0 : 1);

  rpc::Loader::Client loader(*loader_);
  auto launch = loader.launchRequest();
  launch.setName(kWorkerProgram);
  launch.initArguments(1).set(0, "VmWorker");
  // Asked to end as the machine stops, which nothing else would ask of it.
  launch.setBackground(true);
  // Its windows are the guest's.
  launch.setLinux(guest.application.c_str());
  auto restriction = launch.initRestriction();
  std::vector<std::string> given = {"logger", "vfs", "devices:gpu", "devices:gpu-guest", "stats"};
  // A sandbox of its own for each but the shared one, so that it reaches no program on the host by
  // its loopback: a tool's is its bundle's, as if it were opened with a program of its own.
  std::string sandbox;
  switch (guest.kind) {
  case Guest::Kind::kShared:
    given.insert(given.end(), {"network:guests", "windows", "windows:interrupt", "windows:bar",
                               "power.hold", "audio", "open", "open:entries"});
    break;
  case Guest::Kind::kIsolated:
    given.insert(given.end(), {"network:guests", "windows", "windows:interrupt", "windows:bar",
                               "power.hold", "audio", "open"});
    sandbox = "linux-" + guest.name;
    break;
  case Guest::Kind::kTool:
    given.push_back("network");
    for (const auto *use :
         {"windows", "windows:interrupt", "windows:bar", "power.hold", "audio", "open"}) {
      if (std::ranges::contains(guest.uses, use)) {
        given.push_back(use);
      }
    }
    sandbox = "app-" + guest.name;
    break;
  case Guest::Kind::kBase:
    sandbox = "installing-linux";
    break;
  }
  if (!sandbox.empty()) {
    restriction.setTemporary(sandbox.c_str());
  }
  if (worker.local) {
    given.push_back("network:local");
  }
  if (worker.internet) {
    given.push_back("network:internet");
  }
  for (const auto &host : worker.hosts) {
    given.push_back(std::string(network::kHostUse) + host);
  }
  auto uses = restriction.initUses(static_cast<unsigned>(given.size()));
  for (unsigned index = 0; index < uses.size(); ++index) {
    uses.set(index, given[index].c_str());
  }
  restriction.setView(true);
  auto files = restriction.initFiles(granted);
  unsigned index = 0;
  // The files a dialog offers are of the types a program in Linux names.
  files[index++].setPath(applications::kTypesPath);
  // The time zone Linux is given.
  files[index++].setPath(kZoneDirectory);
  if (state) {
    files[index].setPath(guest.state.c_str());
    files[index++].setWrite(true);
    files[index++].setPath(kImageFolder);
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

// What is kept for a guest that it can be given: the folders a view may hold that are directories,
// and the network, and the fonts' folders to read. Nothing but the fonts if the Policy service
// cannot say. One an environment is installed in has the internet, as the person asked for what it
// downloads, and nothing of the host's. One named by http://, which no registry on the internet
// serves, has the local network too where Linux does.
base::Async<VmManager::Access> VmManager::approved(const Guest &guest) {
  Access found;
  if (guest.kind == Guest::Kind::kBase) {
    found.internet = true;
    found.local = guest.name.starts_with("http://") && (co_await approved(shared_)).local;
    co_return found;
  }
  found = co_await policyAccess(guest);
  found.folders = co_await apart([folders = std::move(found.folders)]() mutable {
    for (const auto *fonts : kFontFolders) {
      struct stat status = {};
      if (!holdsPath(folders, fonts) && (stat(fonts, &status) == 0) && S_ISDIR(status.st_mode)) {
        folders.emplace_back(fonts, false);
      }
    }
    return folders;
  });
  co_return found;
}

// What the person has allowed `guest`, which installs no environment, as approved() says.
base::Async<VmManager::Access> VmManager::policyAccess(const Guest &guest) {
  Access found;
  auto opened = co_await base::openService(executor_, "policy");
  if (!opened.ok()) {
    base::logWarning("What %s may use could not be read (%d).", guest.name.c_str(),
                     static_cast<int>(opened.status()));
    co_return found;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Policy::kInterfaceId);
  transport.start();
  rpc::Policy::Client policy(transport);
  auto request = policy.guestAccessRequest();
  request.setGuest(guest.application.c_str());
  auto answer = co_await request.send();
  if (answer.ok()) {
    auto results = answer.results();
    for (auto folder : results.getFolders()) {
      found.folders.emplace_back(folder.getPath().cStr(), folder.getWrite());
    }
    found.folders = co_await apart([folders = std::move(found.folders), home = homePath_] {
      std::vector<std::pair<std::string, bool>> kept;
      for (const auto &[named, write] : folders) {
        struct stat status = {};
        auto path = fromRoot(named);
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
    for (auto host : results.getHosts()) {
      found.hosts.emplace_back(host.cStr());
    }
    found.controllers = results.getControllers();
    // Of what was approved, a tool has what its manifest still declares.
    if (guest.kind == Guest::Kind::kTool) {
      found.local = std::ranges::contains(guest.uses, "network:local");
      found.internet = std::ranges::contains(guest.uses, "network:internet");
      found.hosts.clear();
      for (const auto &use : guest.uses) {
        if (use.starts_with(network::kHostUse)) {
          found.hosts.push_back(use.substr(network::kHostUse.size()));
        }
      }
    }
  } else {
    base::logWarning("What %s may use could not be read (%d).", guest.name.c_str(),
                     static_cast<int>(answer.status()));
  }
  transport.stop();
  co_return found;
}

// Shares `folder`, empty for none, with `guest` where the person allows it, before a command runs
// there, and says whether it is shared. When the guest is not running, the person is asked about
// the network too, until it is answered, and for `hosts` of the internet, whenever one is not. A
// guest starting reads what is approved as it starts; a running one's worker is given whatever
// folders are approved that it does not see, and told them. See services/vms.md#shared-folders.
base::Async<bool> VmManager::share(Guest &guest, std::string folder, std::vector<std::string> hosts,
                                   bool remote) {
  // A running guest keeps the network it started with, and a tool's is on its review sheet.
  auto network = (guest.kind != Guest::Kind::kTool) && (!guest.current || !hosts.empty());
  if (folder.empty() && !network) {
    co_return false;
  }
  if (guest.current && guest.current->session && holdsPath(guest.current->folders, folder) &&
      hosts.empty()) {
    co_return true;
  }
  // One a tool's manifest declares may be approved by another path than where it is.
  auto declared =
      (guest.kind == Guest::Kind::kTool) && holdsPath((co_await approved(guest)).folders, folder);
  if (!declared && !co_await allowed(guest, folder, network, std::move(hosts), remote)) {
    co_return false;
  }

  // A worker launching may have read the folders before this one was approved.
  while (guest.current && !guest.current->ending && !guest.current->session) {
    co_await launched_;
  }
  auto *worker = guest.current;
  if (!worker || worker->ending || holdsPath(worker->folders, folder)) {
    co_return true;
  }
  auto folders = (co_await approved(guest)).folders;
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
  auto connection = worker->guest;
  rpc::VmGuest::Client client(*connection);
  auto told = client.shareRequest();
  auto list = told.initFolders(static_cast<unsigned>(shared.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    list[index].setPath(shared[index].first.c_str());
    list[index].setWrite(shared[index].second);
  }
  co_return (co_await told.send()).ok();
}

// Whether the person lets `guest` use `folder`, if not empty, as they are asked where nothing kept
// answers it, and with `network`, about the network or `hosts` of it.
base::Async<bool> VmManager::allowed(const Guest &guest, std::string folder, bool network,
                                     std::vector<std::string> hosts, bool remote) {
  auto opened = co_await base::openService(executor_, "policy");
  if (!opened.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Policy::kInterfaceId);
  transport.start();
  rpc::Policy::Client policy(transport);
  auto request = policy.shareFolderRequest();
  request.setGuest(guest.application.c_str());
  request.setPath(folder.c_str());
  request.setNetwork(network);
  request.setRemote(remote);
  auto named = request.initHosts(static_cast<unsigned>(hosts.size()));
  for (unsigned index = 0; index < named.size(); ++index) {
    named.set(index, hosts[index].c_str());
  }
  auto answer = co_await request.send();
  transport.stop();
  if (!answer.ok() || !answer.results().getShared()) {
    if (!answer.ok() && (answer.status() != SystemCallError::kNoCall) &&
        (answer.status() != SystemCallError::kRemote)) {
      base::logWarning("Whether %s may use %s could not be asked (%d).", guest.name.c_str(),
                       folder.empty() ? "the network" : folder.c_str(),
                       static_cast<int>(answer.status()));
    }
    co_return false;
  }
  co_return true;
}

base::rpc::Handled Worker::desktop(DesktopContext context) {
  // Those not yet given to what runs them, so that a guest cannot fill the service.
  constexpr size_t kMostCommanding = 64;
  if (commanding < kMostCommanding) {
    manager_.command(*this, context.paramHandles.session.take());
  }
  context.reply();
  co_return;
}

base::Task VmManager::passCommand(Worker *worker, base::Channel session) {
  // The worker's guest is kept for good, but the worker may end while anything is waited for.
  auto &guest = worker->owner;
  ++worker->commanding;
  auto passed = [&] {
    if (held(worker)) {
      --worker->commanding;
    }
  };

  // Desktop, which is all the agent sends until it is answered.
  uint8_t bytes[12];
  size_t have = 0;
  while (have < sizeof(bytes)) {
    ChannelReceiveArguments received = {};
    received.bytes = bytes + have;
    received.size = sizeof(bytes) - have;
    received.mode = ChannelReadMode::kPartial;
    auto status = base::channelReceive(session.handle(), &received);
    if (status == SystemCallError::kNotReady) {
      (void)co_await base::Awaitable(executor_, session.handle());
      continue;
    }
    if ((status != SystemCallError::kSuccess) || !received.size) {
      passed();
      co_return;
    }
    have += received.size;
  }
  agent::Reader reader(bytes, sizeof(bytes));
  auto type = reader.u32();
  auto size = reader.u32();
  auto id = reader.u32();
  if ((type != static_cast<uint32_t>(agent::Type::kDesktop)) || (size != sizeof(id))) {
    passed();
    co_return;
  }

  // Only a program running a command in this very guest is asked, or what runs those of its
  // applications.
  auto *allowed =
      (id == agent::kDesktopApplication) ? co_await serverFor(guest) : commandsOf(guest, id);
  passed();
  if (!held(worker) || worker->ending) {
    co_return;
  }
  auto answer = [&](uint32_t status) {
    auto message = agent::Writer(agent::Type::kDesktopAnswer).u32(status).finish();
    return base::channelWrite(session.handle(), message.data(), message.size(), nullptr, 0) ==
           SystemCallError::kSuccess;
  };
  if (!allowed) {
    (void)answer(agent::kDesktopRefused);
    co_return;
  }
  Reach reach = {guest.name, worker->folders, worker->local, worker->internet, worker->hosts};
  // The shared guest's own files.
  if (!worker->home.empty()) {
    reach.folders.emplace_back(worker->home, true);
  }
  if (!allowed->room()) {
    (void)answer(agent::kDesktopBusy);
  } else if (answer(agent::kDesktopReady)) {
    allowed->give(std::move(session), std::move(reach));
  }
}

AllowedCommands *VmManager::commandsOf(const Guest &guest, uint32_t id) {
  AllowedCommands *last = nullptr;
  for (auto &caller : callers_) {
    if (auto *found = id ? caller->commands(guest, id) : nullptr) {
      last = found;
    }
  }
  return last;
}

base::Async<AllowedCommands *> VmManager::serverFor(Guest &guest) {
  // A Linux tool's manifest says what its programs may run, and no application is opened where an
  // environment is installed.
  if ((guest.kind != Guest::Kind::kShared) && (guest.kind != Guest::Kind::kIsolated)) {
    co_return nullptr;
  }
  auto held = co_await guest.serving.lock();
  // Asked each time, as the answer may have been taken back since.
  auto may = co_await mayCommand(guest);
  auto *found = commandsOf(guest, agent::kDesktopApplication);
  if (found && !may) {
    found->close();
  }
  if (found || !may) {
    co_return may ? found : nullptr;
  }

  // This service holds none of what the commands may use, so what runs them is opened as itself.
  auto opened = co_await base::openService(executor_, "open");
  if (!opened.ok()) {
    co_return nullptr;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
  transport.start();
  rpc::Open::Client broker(transport);
  auto request = broker.linuxRequest();
  request.setGuest(guest.application.c_str());
  guest.awaited = true;
  auto started = co_await request.send();
  transport.stop();
  auto deadline = std::chrono::steady_clock::now() + kServingWait;
  executor_.spawn(wake(kServingWait));
  while (started.ok() && guest.awaited && (std::chrono::steady_clock::now() < deadline)) {
    co_await changed_;
  }
  guest.awaited = false;
  found = commandsOf(guest, agent::kDesktopApplication);
  if (!found) {
    base::logWarning("Nothing runs the host's commands for the applications of %s (%d).",
                     guest.name.c_str(), static_cast<int>(started.status()));
  }
  co_return found;
}

base::rpc::Handled VmManager::serve(Service::ServeContext context, Caller &caller) {
  std::string name = context.params().getGuest().cStr();
  auto answer = [&](SystemCallError status) {
    context.results().setStatus(static_cast<int64_t>(status));
    context.reply();
  };
  auto *guest = (name == shared_.application) ? &shared_ : nullptr;
  for (auto &[key, each] : isolated_) {
    if (each->application == name) {
      guest = each.get();
    }
  }
  if (!guest || !guest->awaited || !co_await actFor(caller.session, *guest)) {
    answer(SystemCallError::kNotFound);
    co_return;
  }
  auto commands = caller.take(*guest, agent::kDesktopApplication);
  if (!commands.valid()) {
    answer(SystemCallError::kNoMemory);
    co_return;
  }
  context.handles.commands = std::move(commands);
  context.results().setProfile(std::string(loader::kInspectProfile).c_str());
  answer(SystemCallError::kSuccess);
  guest->awaited = false;
  changed_.notify();
  co_return;
}

base::Task VmManager::offerControllers(Worker *worker) {
  // The worker may end, and be forgotten, while anything is waited for.
  auto here = [this, worker] { return held(worker) && !worker->ending; };
  if (!here() || worker->offering || !worker->started ||
      ((worker->owner.kind != Guest::Kind::kShared) &&
       (worker->owner.kind != Guest::Kind::kIsolated))) {
    co_return;
  }
  controllers_.start();
  worker->offering = true;
  for (;;) {
    auto next = std::ranges::find_if(controllers_.names(), [&](const std::string &name) {
      return !std::ranges::contains(worker->controllers, name);
    });
    if (next == controllers_.names().end()) {
      break;
    }
    if (!worker->controls) {
      if (worker->refused || !worker->windows) {
        break;
      }
      auto allowed = co_await mayControl(worker->owner);
      if (!here()) {
        co_return;
      }
      worker->controls = allowed;
      worker->refused = !allowed;
      // One may have gone while the person was asked.
      continue;
    }
    auto name = *next;
    worker->controllers.push_back(name);
    auto device = co_await controllers_.open(name);
    if (!here()) {
      co_return;
    }
    if (!device.valid()) {
      continue;
    }
    auto connection = worker->guest;
    rpc::VmGuest::Client guest(*connection);
    auto request = guest.controllerRequest();
    request.handles.device = std::move(device);
    (void)co_await request.send();
    if (!here()) {
      co_return;
    }
  }
  worker->offering = false;
}

// Whether the person lets `guest` use the computer's game controllers, as they are asked where they
// have not answered.
base::Async<bool> VmManager::mayControl(const Guest &guest) {
  auto opened = co_await base::openService(executor_, "policy");
  if (!opened.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Policy::kInterfaceId);
  transport.start();
  rpc::Policy::Client policy(transport);
  auto request = policy.useControllersRequest();
  request.setGuest(guest.application.c_str());
  auto answer = co_await request.send();
  transport.stop();
  if (!answer.ok()) {
    base::logWarning("Whether %s may use game controllers could not be asked (%d).",
                     guest.name.c_str(), static_cast<int>(answer.status()));
    co_return false;
  }
  co_return answer.results().getAllowed();
}

// Whether the person lets the applications of `guest` run the host's commands, asked the same way.
base::Async<bool> VmManager::mayCommand(const Guest &guest) {
  auto opened = co_await base::openService(executor_, "policy");
  if (!opened.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Policy::kInterfaceId);
  transport.start();
  rpc::Policy::Client policy(transport);
  auto request = policy.useDesktopRequest();
  request.setGuest(guest.application.c_str());
  auto answer = co_await request.send();
  transport.stop();
  if (!answer.ok()) {
    base::logWarning("Whether %s may run commands could not be asked (%d).", guest.name.c_str(),
                     static_cast<int>(answer.status()));
    co_return false;
  }
  co_return answer.results().getAllowed();
}

void VmManager::keepPorts(const std::vector<uint32_t> &ports) {
  auto path = shared_.state + kGuestPortsName;
  if (ports.empty()) {
    (void)unlink(path.c_str());
    return;
  }
  std::string text;
  for (auto port : ports) {
    text += std::to_string(port) + "\n";
  }
  auto temporary = path + ".new";
  auto *file = fopen(temporary.c_str(), "w");
  auto written = file && (fwrite(text.data(), 1, text.size(), file) == text.size());
  if (file) {
    written = (fclose(file) == 0) && written;
  }
  if (!written || (rename(temporary.c_str(), path.c_str()) != 0)) {
    base::logWarning("The ports of Linux's servers could not be kept: %s.", strerror(errno));
    (void)unlink(temporary.c_str());
  }
}

void VmManager::listenSaved() {
  if (access((shared_.state + kGuestStateName).c_str(), F_OK) != 0) {
    return;
  }
  auto *file = fopen((shared_.state + kGuestPortsName).c_str(), "r");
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
  if (!ports.empty() && !shared_.current) {
    servers_.listen(ports);
  }
}

base::Task VmManager::watch(Worker *worker) {
  (void)co_await base::Awaitable(executor_, worker->process.handle());
  if (!worker->started) {
    worker->fail(SystemCallError::kUnexpected);
  }
  worker->exited = true;
  // The shared guest, saved as it ended, still answers at its servers' ports.
  if ((worker->owner.kind == Guest::Kind::kShared) && !worker->ports.empty() && !shared_.current &&
      (access((shared_.state + kGuestStateName).c_str(), F_OK) == 0)) {
    servers_.listen(worker->ports);
  }
  retire(*worker);
  worker->ending = true;
  if (auto *commands = commandsOf(worker->owner, agent::kDesktopApplication)) {
    commands->close();
  }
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

// vms.guests: creates guests for programs the person let run them.
class GuestsService : public rpc::Guests::Service {
public:
  base::rpc::Handled create(CreateContext context) override {
    GuestHandle guest;
    VmarHandle memory;
    auto status = base::guestCreate(base::systemHandle(), context.paramHandles.payer.handle(),
                                    context.params().getOptions(), &guest, &memory);
    if (status == SystemCallError::kSuccess) {
      context.handles.guest = base::OwnedHandle(guest);
      context.handles.memory = base::Vmar(memory);
    }
    context.results().setStatus(static_cast<int64_t>(status));
    context.reply();
    co_return;
  }
};

// Answers the Loader's Provider.connect for its services: a VmManager channel for `vms`, the
// namespace's FileSystem channel for filesystem.linux, a connection to Docker's socket for
// vms.docker, and a Guests channel for vms.guests.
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
      manager_.docker(context.paramHandles.client.take(), context.params().getRemote() != 0);
    } else if (service == kGuestsService) {
      std::erase_if(monitors_,
                    [](const auto &server) { return server->finished() && server->idle(); });
      monitors_.push_back(std::make_unique<rpc::Guests::Server>(
          executor_, context.paramHandles.client.take(), guests_));
      monitors_.back()->start();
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
      manager_.connect(context.paramHandles.client.take(), allowed, context.params().getSession(),
                       context.params().getRemote() != 0, std::move(launchers));
    }
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  VmManager &manager_;
  FileSystemService files_;
  std::vector<std::unique_ptr<rpc::FileSystem::Server>> fileSystems_;
  GuestsService guests_;
  std::vector<std::unique_ptr<rpc::Guests::Server>> monitors_;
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
    auto disk = std::string(desktop::vms::kLinuxState) + desktop::vms::kDiskName;
    if (!access(desktop::vms::kLinuxKernel, F_OK) && !access(disk.c_str(), F_OK)) {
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

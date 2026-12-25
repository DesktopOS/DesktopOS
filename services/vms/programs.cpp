/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The host's commands that programs in Linux run
 *   Desktop VM Manager
 **********************************************************/
#include "programs.h"
#include "agent.h"
#include "authority.h"
#include <algorithm>
#include <base/async.h>
#include <base/executor.h>
#include <base/files.h>
#include <base/process.h>
#include <base/readiness.h>
#include <base/rpc/client.h>
#include <base/spawn.h>
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <chrono>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <memory>
#include <mutex>
#include <optional>
#include <pty.h>
#include <set>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <vms.rpc.h>

namespace desktop::vms {
namespace {

// The most commands that run at once, so that a guest cannot fill the host with them.
constexpr size_t kMostCommands = 32;

// How long output is waited for once a command's process ends, for what others it started write.
constexpr auto kDrainTime = std::chrono::milliseconds(200);

// What is read of a command's output at once, and how much of its input may wait to be written.
constexpr size_t kPiece = 16 << 10;
constexpr size_t kMostInput = 256 << 10;

// A shell's exit statuses for a command it could not find or start, and one a signal ended.
constexpr uint32_t kNotRun = 127;

// This process's variables that a command is given: where things are and who the person is, as
// others may hold what they give their own programs, such as keys.
constexpr const char *kGivenVariables[] = {"PATH", "HOME",  "USER", "LOGNAME",
                                           "LANG", "SHELL", "TZ",   "TMPDIR"};
// And those a program in Linux may name: its terminal's.
constexpr std::string_view kTerminalVariables[] = {"TERM", "COLORTERM"};

// The processes of the commands that run, which have not been collected.
std::mutex runningLock;
std::set<pid_t> running;

bool has(const settings::sandbox::Profile &profile, std::string_view use) {
  return std::ranges::contains(profile.uses, use);
}

bool shows(const settings::sandbox::Profile &profile, std::string_view path) {
  filesystem::FileView view;
  view.full = !profile.view;
  for (const auto &[named, write] : profile.files) {
    view.grants.push_back({.path = named, .write = write});
  }
  return filesystem::view::covered(view, path);
}

// One command, from when it is asked for until it has ended and said so.
class Command : public std::enable_shared_from_this<Command> {
public:
  Command(base::Executor &executor, base::Channel session, settings::sandbox::Profile profile)
      : executor_(executor), session_(std::move(session)), profile_(std::move(profile)) {}

  ~Command() {
    close(input_);
    for (auto &output : outputs_) {
      close(output);
    }
  }

  void start() {
    executor_.spawn(take(shared_from_this()));
    executor_.spawn(follow(shared_from_this()));
  }

private:
  // One of this process's ends of the command's streams, and the event its readiness is on.
  struct End {
    int descriptor = -1;
    EventHandle readiness;
    // For output: whether there is no more, and whether all there is has been sent.
    bool ended = true;
    bool idle = true;
  };

  static void close(End &end) {
    if (end.descriptor >= 0) {
      (void)base::handleClose(end.readiness);
      ::close(end.descriptor);
      end = End();
    }
  }

  // Takes `descriptor`, to read or write without waiting.
  static bool open(End &end, int descriptor) {
    const auto *files = base::fileOperations();
    end.descriptor = descriptor;
    end.ended = end.idle = false;
    return files && files->readinessEvent && !fcntl(descriptor, F_SETFL, O_NONBLOCK) &&
           !fcntl(descriptor, F_SETFD, FD_CLOEXEC) &&
           !files->readinessEvent(descriptor, &end.readiness);
  }

  // Sends a whole message, waiting for room. False once the far end has gone.
  base::Async<bool> send(std::string message) {
    // One at a time, as each stream sends from a coroutine of its own.
    auto held = co_await sending_.lock();
    while (session_.valid()) {
      auto error =
          base::channelWrite(session_.handle(), message.data(), message.size(), nullptr, 0);
      if (error != SystemCallError::kNotReady) {
        co_return error == SystemCallError::kSuccess;
      }
      (void)co_await base::Awaitable(executor_, session_.handle(),
                                     kSignalWritable | kSignalPeerClosed);
    }
    co_return false;
  }

  base::Async<bool> say(uint32_t stream, std::string text) {
    co_return co_await send(
        agent::Writer(agent::Type::kOutput).u32(stream).bytes(text.data(), text.size()).finish());
  }

  // Ends the session, having said how the command ended.
  base::Async<bool> exit(uint32_t kind, uint32_t value) {
    (void)co_await send(agent::Writer(agent::Type::kExit).u32(kind).u32(value).finish());
    finished_ = true;
    session_ = base::Channel();
    room_.notify();
    co_return true;
  }

  // Says why the command does not run, as a shell does, and ends the session.
  base::Async<bool> refuse(std::string why) {
    (void)co_await say(agent::kStandardError, "desktop: " + why + "\n");
    co_return co_await exit(agent::kExitCode, kNotRun);
  }

  // Reads what the program in Linux sends: Start, then the command's input and the size of its
  // terminal.
  base::Task take(std::shared_ptr<Command> self) {
    agent::Framer framer;
    std::vector<char> buffer(agent::kMostPayload + 8);
    auto started = false;
    while (session_.valid() && !finished_) {
      ChannelReceiveArguments received = {};
      received.bytes = buffer.data();
      received.size = buffer.size();
      received.mode = ChannelReadMode::kPartial;
      auto error = base::channelReceive(session_.handle(), &received);
      if (error == SystemCallError::kNotReady) {
        (void)co_await base::Awaitable(executor_, session_.handle());
        continue;
      }
      if (error != SystemCallError::kSuccess) {
        break;
      }
      framer.add(buffer.data(), received.size);
      agent::Type type;
      std::string payload;
      auto malformed = false;
      while (framer.next(type, payload, malformed)) {
        agent::Reader reader(reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
        if (!started) {
          started = true;
          if ((type != agent::Type::kStart) || !co_await begin(reader)) {
            malformed = !finished_;
            break;
          }
        } else if (type == agent::Type::kInput) {
          waiting_ += payload;
          given_.notify();
        } else if (type == agent::Type::kInputEnd) {
          // On a terminal, the end of input is its end-of-file character.
          inputEnded_ = !terminal_;
          given_.notify();
        } else if (type == agent::Type::kResize) {
          winsize size = {};
          size.ws_row = reader.u16();
          size.ws_col = reader.u16();
          if (terminal_ && !reader.failed() && (outputs_[0].descriptor >= 0)) {
            (void)ioctl(outputs_[0].descriptor, TIOCSWINSZ, &size);
          }
        }
      }
      if (malformed) {
        session_ = base::Channel();
        hangUp();
        break;
      }
      while ((waiting_.size() > kMostInput) && !finished_) {
        co_await room_;
      }
    }
  }

  // Waits for the far end to go, which hangs up on the command.
  base::Task follow(std::shared_ptr<Command> self) {
    (void)co_await base::Awaitable(executor_, session_.handle(), kSignalPeerClosed);
    if (!finished_) {
      hangUp();
    }
  }

  void hangUp() {
    if (pid_ > 0) {
      (void)kill(pid_, SIGHUP);
    }
    waiting_.clear();
    inputEnded_ = true;
    given_.notify();
    room_.notify();
  }

  // Starts what Start asks for. False when it could not, having said why, unless Start itself could
  // not be read.
  base::Async<bool> begin(agent::Reader &reader) {
    auto flags = reader.u32();
    winsize size = {};
    size.ws_row = reader.u16();
    size.ws_col = reader.u16();
    auto texts = [&] {
      std::vector<std::string> read;
      for (auto count = reader.u32(); count && !reader.failed(); --count) {
        read.emplace_back(reader.text());
      }
      return read;
    };
    auto arguments = texts();
    auto named = texts();
    std::string directory(reader.text());
    if (reader.failed()) {
      co_return false;
    }
    terminal_ = flags & agent::kStartTerminal;
    if (arguments.empty()) {
      (void)co_await say(agent::kStandardOut, guideTo(profile_));
      (void)co_await exit(agent::kExitCode, 0);
      co_return false;
    }
    {
      std::lock_guard held(runningLock);
      if (running.size() >= kMostCommands) {
        arguments.clear();
      }
    }
    if (arguments.empty()) {
      (void)co_await refuse("too many commands are running");
      co_return false;
    }
    auto error = launch(arguments, named, directory, size);
    if (error) {
      auto why = (error == ENOENT)   ? "not found"
                 : (error == EACCES) ? "not allowed under " + profile_.name
                                     : std::string(strerror(error));
      (void)co_await refuse(arguments[0] + ": " + why);
      co_return false;
    }
    executor_.spawn(feed(shared_from_this()));
    for (uint32_t stream = 0; stream < 2; ++stream) {
      if (outputs_[stream].descriptor >= 0) {
        executor_.spawn(relay(shared_from_this(), stream));
      }
    }
    executor_.spawn(collect(shared_from_this()));
    co_return true;
  }

  // Starts the command, and gives an errno value.
  int launch(const std::vector<std::string> &arguments, const std::vector<std::string> &named,
             const std::string &directory, const winsize &size) {
    int theirs[3] = {-1, -1, -1};
    int ours[3] = {-1, -1, -1};
    auto discard = [&] {
      for (auto descriptor : theirs) {
        if (descriptor >= 0) {
          ::close(descriptor);
        }
      }
    };
    int error = 0;
    if (terminal_) {
      int slave = -1;
      if (openpty(&ours[0], &slave, nullptr, nullptr, &size)) {
        return errno;
      }
      theirs[0] = slave;
      if (!open(outputs_[0], ours[0]) || ((ours[0] = dup(outputs_[0].descriptor)) < 0) ||
          !open(input_, ours[0])) {
        error = EIO;
      }
    } else {
      for (int stream = 0; !error && (stream < 3); ++stream) {
        int ends[2];
        if (pipe2(ends, O_CLOEXEC)) {
          error = errno;
          break;
        }
        theirs[stream] = ends[stream ? 1 : 0];
        if (!open(stream ? outputs_[stream - 1] : input_, ends[stream ? 0 : 1])) {
          error = EIO;
        }
      }
    }
    if (error) {
      discard();
      return error;
    }

    std::vector<std::string> variables;
    for (const auto *name : kGivenVariables) {
      if (const auto *value = getenv(name)) {
        variables.push_back(std::string(name) + "=" + value);
      }
    }
    for (const auto &variable : named) {
      if (std::ranges::contains(kTerminalVariables,
                                std::string_view(variable).substr(0, variable.find('=')))) {
        variables.push_back(variable);
      }
    }
    auto pointers = [](const std::vector<std::string> &texts) {
      std::vector<const char *> list;
      for (const auto &text : texts) {
        list.push_back(text.c_str());
      }
      return list;
    };
    auto argumentList = pointers(arguments);
    auto environmentList = pointers(variables);
    auto useList = pointers(profile_.uses);
    std::vector<base::SpawnFileGrant> files;
    for (const auto &[path, write] : profile_.files) {
      files.push_back({path.c_str(), write});
    }
    base::SpawnRestriction restriction;
    restriction.uses = useList.data();
    restriction.useCount = useList.size();
    restriction.jit = profile_.jit;
    restriction.view = profile_.view;
    restriction.files = files.data();
    restriction.fileCount = files.size();
    restriction.temporary = profile_.temporary.c_str();
    restriction.bounds = true;

    // The folder the program in Linux runs in is at the same path here, where it is shared.
    struct stat status = {};
    auto here = filesystem::view::checkPath(directory) && shows(profile_, directory) &&
                !stat(directory.c_str(), &status) && S_ISDIR(status.st_mode);

    base::SpawnRequest request;
    request.name = arguments[0].c_str();
    request.arguments = argumentList.data();
    request.argumentCount = argumentList.size();
    request.environment = environmentList.data();
    request.environmentCount = environmentList.size();
    request.directory = here ? directory.c_str() : "/";
    request.input = theirs[0];
    request.output = terminal_ ? theirs[0] : theirs[1];
    request.error = terminal_ ? theirs[0] : theirs[2];
    request.restriction = &restriction;
    uint64_t child = 0;
    {
      // So that hangUpCommands knows of every one there is.
      std::lock_guard held(runningLock);
      error = base::spawn(request, &child);
      if (!error) {
        pid_ = static_cast<pid_t>(child);
        running.insert(pid_);
      }
    }
    discard();
    ProcessHandle process;
    if (!error && !base::childProcess(child, &process)) {
      process_ = base::Process(process);
    }
    return error;
  }

  // Writes the command's input as it takes it.
  base::Task feed(std::shared_ptr<Command> self) {
    while (input_.descriptor >= 0) {
      if (waiting_.empty()) {
        if (inputEnded_ || finished_) {
          break;
        }
        co_await given_;
        continue;
      }
      auto count = write(input_.descriptor, waiting_.data(), waiting_.size());
      if (count > 0) {
        waiting_.erase(0, static_cast<size_t>(count));
        room_.notify();
      } else if ((count < 0) && (errno == EAGAIN)) {
        (void)co_await base::Awaitable(executor_, input_.readiness,
                                       base::readinessSignals(base::kReadinessWritable));
      } else if ((count < 0) && (errno == EINTR)) {
        continue;
      } else {
        // It reads no more. What still comes is let go.
        break;
      }
    }
    close(input_);
    while (!finished_) {
      waiting_.clear();
      room_.notify();
      co_await given_;
    }
  }

  // Sends what the command writes to one stream until there is no more.
  base::Task relay(std::shared_ptr<Command> self, uint32_t index) {
    auto &output = outputs_[index];
    auto stream = index ? agent::kStandardError : agent::kStandardOut;
    std::vector<char> buffer(kPiece);
    while (!finished_) {
      auto count = read(output.descriptor, buffer.data(), buffer.size());
      if (count > 0) {
        // Read and let go once nothing takes it, so that the command does not wait on it.
        (void)co_await say(stream, std::string(buffer.data(), static_cast<size_t>(count)));
      } else if ((count < 0) && (errno == EAGAIN)) {
        output.idle = true;
        quiet_.notify();
        (void)co_await base::Awaitable(executor_, output.readiness,
                                       base::readinessSignals(base::kReadinessReadable));
        output.idle = false;
      } else if ((count < 0) && (errno == EINTR)) {
        continue;
      } else {
        break;
      }
    }
    output.ended = output.idle = true;
    quiet_.notify();
  }

  // Waits for the command to end, and then for the rest of its output, and says how it ended.
  base::Task collect(std::shared_ptr<Command> self) {
    if (process_.valid()) {
      (void)co_await base::Awaitable(executor_, process_.handle());
    }
    int status = 0;
    uint64_t ended = 0;
    {
      std::lock_guard held(runningLock);
      (void)base::waitFor(static_cast<uint64_t>(pid_), true, &ended, &status);
      running.erase(pid_);
      pid_ = 0;
    }
    executor_.spawn(drain(shared_from_this()));
    auto done = [&] {
      return std::ranges::all_of(
          outputs_, [&](const End &output) { return output.ended || (drained_ && output.idle); });
    };
    while (!done()) {
      co_await quiet_;
    }
    if (WIFSIGNALED(status)) {
      (void)co_await exit(agent::kExitSignal, static_cast<uint32_t>(WTERMSIG(status)));
    } else {
      (void)co_await exit(agent::kExitCode, static_cast<uint32_t>(WEXITSTATUS(status)));
    }
    // Which ends the waits on them, and what their coroutines do.
    given_.notify();
    for (auto &output : outputs_) {
      (void)base::handleClose(output.readiness);
      output.readiness = EventHandle();
    }
  }

  base::Task drain(std::shared_ptr<Command> self) {
    auto timer = base::Timer::create();
    timer.setAfter(kDrainTime);
    co_await base::Awaitable(executor_, timer.handle());
    drained_ = true;
    quiet_.notify();
  }

  base::Executor &executor_;
  base::Channel session_;
  settings::sandbox::Profile profile_;
  base::AsyncMutex sending_{executor_};

  bool terminal_ = false;
  pid_t pid_ = 0;
  base::Process process_;
  End input_;
  End outputs_[2];

  // Input that came and is not yet written, whether that is all of it, and what waits for it and
  // for room for it.
  std::string waiting_;
  bool inputEnded_ = false;
  base::Waiters given_{executor_};
  base::Waiters room_{executor_};

  // Notified as output has all been sent, or has been waited for long enough.
  base::Waiters quiet_{executor_};
  bool drained_ = false;

  // The session has been told how the command ended.
  bool finished_ = false;
};

base::Task answer(base::Executor &executor, base::Channel channel,
                  settings::sandbox::Profile profile) {
  base::rpc::Client transport(executor, std::move(channel), rpc::HostCommands::kInterfaceId);
  transport.start();
  rpc::HostCommands::Client commands(transport);
  for (;;) {
    auto next = co_await commands.nextRequest().send();
    if (!next.ok()) {
      break;
    }
    auto given = next.results();
    Reach reach;
    reach.guest = given.getGuest().cStr();
    for (auto folder : given.getFolders()) {
      reach.folders.emplace_back(folder.getPath().cStr(), folder.getWrite());
    }
    reach.local = given.getLocal();
    reach.internet = given.getInternet();
    for (auto host : given.getHosts()) {
      reach.hosts.emplace_back(host.cStr());
    }
    std::make_shared<Command>(executor, next.handles.session.take(), bounded(profile, reach))
        ->start();
  }
  transport.stop();
}
} // namespace

std::thread serveCommands(base::Channel commands, settings::sandbox::Profile profile) {
  return std::thread([commands = std::move(commands), profile = std::move(profile)]() mutable {
    base::Executor executor;
    if (!executor.valid()) {
      return;
    }
    executor.spawn(answer(executor, std::move(commands), std::move(profile)));
    executor.run();
  });
}

void hangUpCommands() {
  std::lock_guard held(runningLock);
  for (auto pid : running) {
    (void)kill(pid, SIGHUP);
  }
}

std::string guideTo(const settings::sandbox::Profile &profile) {
  std::string guide = "usage: desktop COMMAND [ARGUMENT ...]\n"
                      "  run COMMAND on DesktopOS, which this Linux runs in, and exit with its "
                      "status\n\n"
                      "Allowed under " +
                      profile.name + ":\n";
  auto add = [&](std::string what, const char *how) {
    what.resize(std::max<size_t>(what.size(), 28), ' ');
    guide += "  " + what + how + "\n";
  };
  if (shows(profile, "/User/Settings")) {
    add("read settings", "Settings list, Settings get KEY, Settings describe KEY");
  }
  if (has(profile, "policy:propose")) {
    add("ask to change settings", "Settings propose KEY=VALUE ...");
  }
  if (has(profile, "stats")) {
    add("list programs", "ps, top");
    add("see memory and time used", "free, uptime");
    add("see disks and devices", "df, mount, lsdev");
    add("read kernel values", "sysctl");
  }
  if (has(profile, "power.status") || has(profile, "power")) {
    add("see the battery", "battery");
  }
  if (has(profile, "logger:read")) {
    add("read the system log", "logview, logview -w");
  }
  std::string reached;
  for (const auto &use : profile.uses) {
    std::string where = (use == "network:internet")          ? "the internet"
                        : (use == "network:local")           ? "the local network"
                        : use.starts_with(network::kHostUse) ? use.substr(network::kHostUse.size())
                                                             : "";
    if (!where.empty()) {
      reached += (reached.empty() ? "" : ", ") + where;
    }
  }
  if (!reached.empty()) {
    add("reach", reached.c_str());
  }
  for (const auto &[path, write] : profile.files) {
    if (!std::ranges::contains(kSystemFolders, std::string_view(path))) {
      add(write ? "change files in" : "read files in", path.c_str());
    }
  }
  guide += "Exits with 127 where COMMAND cannot be found or started.\n";
  return guide;
}
} // namespace desktop::vms

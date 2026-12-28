/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   linux: a command in the Linux guest
 *   Desktop VM Manager
 **********************************************************/
#include "agent.h"
#include "programs.h"
#include <applications/identity.h>
#include <atomic>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/signal.h>
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <base/system/time.h>
#include <condition_variable>
#include <errno.h>
#include <limits.h>
#include <mutex>
#include <network/hosts.h>
#include <optional>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/ioctl.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vms.rpc.h>

// Runs a command in a Linux guest, or a shell with none, and exits as it does: in the one every
// command shares, an isolated one, or an installed Linux tool's, whose command it is. A terminal is
// carried to one the agent makes for the command: its input in raw mode, and its size as it
// changes. Otherwise standard input, output and error are carried as streams. See
// services/vms.md#running-a-command.
//
//   linux [--isolated NAME [--host HOST] ...] [--environment NAME] [--desktop PROFILE] [--install]
//         [command [argument ...]]
//   linux [--install] --tool PROGRAM [argument ...]
//   linux --list
//   linux --remove NAME
//
// `linux --serve GUEST` is the Open service's (Open.linux): it runs the host's commands that a
// guest's applications ask for, until VmManager ends it.
namespace {
using namespace desktop;
using namespace desktop::vms;

// The session input is sent on, or zero while there is none, as between the one that installs an
// environment and the command's. Held by what sends input, so that it is not closed meanwhile.
std::mutex sending;
std::condition_variable opened;
std::atomic<uint64_t> session = 0;
ChannelHandle current() { return ChannelHandle(session.load()); }

termios original;
bool raw = false;

void restore() {
  if (raw) {
    tcsetattr(STDIN_FILENO, TCSANOW, &original);
    raw = false;
  }
}

void ended(int signal) {
  restore();
  hangUpCommands();
  _exit(128 + signal);
}

// Writes a whole message, waiting for room in the channel.
bool send(const std::string &message, PortHandle port) {
  for (;;) {
    auto error = base::channelWrite(current(), message.data(), message.size(), nullptr, 0);
    if (error != SystemCallError::kNotReady) {
      return error == SystemCallError::kSuccess;
    }
    if (base::objectWaitAsync(current(), port, 0, kSignalWritable | kSignalPeerClosed, kWaitOnce) !=
        SystemCallError::kSuccess) {
      return false;
    }
    PortPacket packet;
    size_t count = 1;
    (void)base::portWait(port, &packet, &count, kDeadlineNever);
  }
}

// The terminal's size, as a Resize message's fields are: rows, then columns.
bool size(uint16_t &rows, uint16_t &columns) {
  winsize window = {};
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &window) != 0) {
    return false;
  }
  rows = window.ws_row;
  columns = window.ws_col;
  return true;
}

void resized(int) {
  auto saved = errno;
  uint16_t rows = 0, columns = 0;
  if (session.load() && size(rows, columns)) {
    uint8_t message[12] = {};
    uint32_t header[2] = {static_cast<uint32_t>(agent::Type::kResize), 4};
    memcpy(message, header, sizeof(header));
    memcpy(message + 8, &rows, 2);
    memcpy(message + 10, &columns, 2);
    // One message, written whole or not at all, so it never splits another.
    (void)base::channelWrite(current(), message, sizeof(message), nullptr, 0);
  }
  errno = saved;
}

// Sends a message of input on the session there is, waiting for one while there is none.
void sendInput(const std::string &message, PortHandle port) {
  std::unique_lock held(sending);
  opened.wait(held, [] { return session.load() != 0; });
  // A session that has ended takes no more, and another may follow it.
  (void)send(message, port);
}

// Carries standard input to the command, and says when it ends.
void carryInput() {
  PortHandle port;
  if (base::portCreate(&port) != SystemCallError::kSuccess) {
    return;
  }
  char buffer[16 << 10];
  for (;;) {
    auto count = read(STDIN_FILENO, buffer, sizeof(buffer));
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      sendInput(agent::Writer(agent::Type::kInputEnd).finish(), port);
      return;
    }
    sendInput(agent::Writer(agent::Type::kInput).bytes(buffer, static_cast<size_t>(count)).finish(),
              port);
  }
}

bool writeAll(int descriptor, const char *data, size_t size) {
  while (size) {
    auto count = write(descriptor, data, size);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      return false;
    }
    data += count;
    size -= static_cast<size_t>(count);
  }
  return true;
}

[[noreturn]] void fail(const std::string &message) {
  restore();
  hangUpCommands();
  fprintf(stderr, "linux: %s\n", message.c_str());
  exit(1);
}

// What the command line asks for.
struct Options {
  std::string environment;
  std::string isolated;
  // A Linux tool's program, which a command's arguments are then for.
  std::string tool;
  std::vector<std::string> hosts;
  bool install = false;
  // The sandbox profile the host's commands that programs in Linux run are run under, if they may
  // run any.
  std::optional<settings::sandbox::Profile> desktop;
  std::vector<std::string> command;

  // The guest of its own the command runs in, as the service and as a person names it.
  const std::string &guest() const { return tool.empty() ? isolated : tool; }
  std::string named() const { return tool.empty() ? isolated : tool.substr(tool.rfind('/') + 1); }
};

// Whether standard input and output are both a terminal, and whether what carries input and follows
// the terminal has started.
bool terminal = false;
bool carrying = false;

// Has a session's far end start what `start` says, carries it until it exits, and gives its status
// as this program would exit with. Input is carried if `input` says so.
int carry(base::Channel channel, const std::string &start, bool input) {
  PortHandle port;
  if (base::portCreate(&port) != SystemCallError::kSuccess) {
    fail("Could not start.");
  }
  auto handle = channel.release();
  {
    std::lock_guard held(sending);
    session = static_cast<uint64_t>(handle);
    if (!send(start, port)) {
      fail("Linux stopped.");
    }
  }
  opened.notify_all();

  if (terminal && (tcgetattr(STDIN_FILENO, &original) == 0)) {
    auto changed = original;
    cfmakeraw(&changed);
    raw = tcsetattr(STDIN_FILENO, TCSANOW, &changed) == 0;
  }
  if (input && !carrying) {
    carrying = true;
    std::thread(carryInput).detach();
  }

  // What it writes, until it exits.
  agent::Framer framer;
  std::vector<uint8_t> buffer(65536);
  for (;;) {
    size_t bytes = buffer.size();
    size_t handles = 0;
    auto error = base::channelRead(current(), buffer.data(), &bytes, nullptr, &handles);
    if (error == SystemCallError::kNotReady) {
      if (base::objectWaitAsync(current(), port, 1, kSignalReady | kSignalPeerClosed, kWaitOnce) !=
          SystemCallError::kSuccess) {
        fail("Linux stopped.");
      }
      PortPacket packet;
      size_t count = 1;
      (void)base::portWait(port, &packet, &count, kDeadlineNever);
      continue;
    }
    if (error != SystemCallError::kSuccess) {
      fail("Linux stopped.");
    }
    framer.add(buffer.data(), bytes);
    agent::Type type;
    std::string message;
    bool malformed = false;
    while (framer.next(type, message, malformed)) {
      agent::Reader reader(reinterpret_cast<const uint8_t *>(message.data()), message.size());
      if (type == agent::Type::kOutput) {
        auto stream = reader.u32();
        auto data = reader.rest();
        writeAll((stream == agent::kStandardError) ? STDERR_FILENO : STDOUT_FILENO, data.data(),
                 data.size());
      } else if (type == agent::Type::kExit) {
        auto kind = reader.u32();
        auto value = reader.u32();
        restore();
        // The far end goes on taking input until the session closes, so this does not wait long.
        std::lock_guard held(sending);
        session = 0;
        (void)base::handleClose(handle);
        (void)base::handleClose(port);
        return (kind == agent::kExitSignal) ? 128 + static_cast<int>(value)
                                            : static_cast<int>(value & 0xff);
      }
    }
    if (malformed) {
      fail("Linux sent a malformed message.");
    }
  }
}

// The Start message for `arguments` in `environment`, in `directory`, whose programs run the
// host's commands as `allowed`, or 0 for none.
std::string startMessage(uint32_t flags, const std::vector<std::string> &arguments,
                         const std::string &directory, const std::string &environment,
                         uint32_t allowed = 0) {
  uint16_t rows = 0, columns = 0;
  if (terminal) {
    size(rows, columns);
    flags |= agent::kStartTerminal;
  }
  std::vector<std::string> variables;
  for (auto *name : {"TERM", "COLORTERM"}) {
    if (auto *value = getenv(name)) {
      variables.push_back(std::string(name) + "=" + value);
    }
  }
  // The Terminal this runs in, which comes back with the same one after a restart.
  const char *window = terminal ? getenv("TERM_SESSION_ID") : nullptr;
  auto start = agent::Writer(agent::Type::kStart)
                   .u32(flags)
                   .u16(rows)
                   .u16(columns)
                   .texts(arguments)
                   .texts(variables)
                   .text(directory)
                   .text(environment)
                   .text(window ? window : "")
                   .u32(allowed)
                   .finish();
  if (start.empty()) {
    fail("The command is too long.");
  }
  return start;
}

// Says why there is no session, and exits.
[[noreturn]] void refuse(SystemCallError status, const Options &options,
                         const std::string &environment) {
  switch (status) {
  case SystemCallError::kNotFound:
    fail("Linux is not installed.");
  case SystemCallError::kNoCall:
    fail("This computer cannot run virtual machines.");
  case SystemCallError::kInvalid:
    fail(environment.empty() ? options.tool + " is not an installed Linux tool."
                             : environment + " is not an image name.");
  case SystemCallError::kCanceled:
    fail(options.named() + " was not opened.");
  case SystemCallError::kRemote:
    fail("Answer this at the computer.");
  case SystemCallError::kExists:
    if (!options.tool.empty()) {
      fail(options.named() + " has files made with " + environment + ", and names another image " +
           "now. Delete them with linux --remove " + options.tool + ".");
    }
    fail(options.isolated + " was made with " + environment +
         ". Leave out --environment to use it.");
  case SystemCallError::kBusy:
    fail(options.named() + " is in use, and cannot be given another host until it is not.");
  case SystemCallError::kAccessDenied:
    fail("The files of " + options.named() + " could not be made. The log says why.");
  default:
    fail("Linux could not start. The log says why.");
  }
}

// The sandbox profile the host's commands run under, by its name. Exits if it cannot be one.
settings::sandbox::Profile profileNamed(const std::string &name) {
  settings::sandbox::Profile profile;
  std::string error;
  if (!settings::sandbox::read(name, profile, error)) {
    error[0] = static_cast<char>(toupper(static_cast<unsigned char>(error[0])));
    fail(error + ".");
  }
  if (profile.full) {
    fail(profile.name + " limits nothing. Name another profile, such as Inspect.");
  }
  return profile;
}

// Asks for a session for the command, in this directory, which the service shares with Linux where
// the person allows it, and then names as where the command starts.
auto ask(rpc::VmManager::Client &manager, const Options &options, bool prepared) {
  char resolved[PATH_MAX];
  auto request = manager.runRequest();
  request.setDirectory(realpath(".", resolved) ? resolved : "");
  request.setGuest(options.guest().c_str());
  request.setEnvironment(options.environment.c_str());
  auto hosts = request.initHosts(static_cast<unsigned>(options.hosts.size()));
  for (unsigned index = 0; index < hosts.size(); ++index) {
    hosts.set(index, options.hosts[index].c_str());
  }
  request.setPrepared(prepared);
  request.setDesktop(options.desktop.has_value());
  auto answer = request.send().wait();
  if (!answer.ok()) {
    fail("Linux is not available.");
  }
  auto results = answer.results();
  if (auto status = static_cast<SystemCallError>(results.getStatus());
      status != SystemCallError::kSuccess) {
    refuse(status, options, results.getEnvironment().cStr());
  }
  return answer;
}

// Has `environment` installed for isolated guests, asking the person on a terminal unless told to
// install it. Exits if it was not.
void install(rpc::VmManager::Client &manager, const Options &options,
             const std::string &environment) {
  if (!terminal && !options.install) {
    fail(environment + " is not installed. Download it with linux --install " +
         (options.tool.empty() ? "--isolated " : "--tool ") + options.guest() + ".");
  }
  auto request = manager.prepareRequest();
  request.setEnvironment(environment.c_str());
  auto answer = request.send().wait();
  if (!answer.ok()) {
    fail("Linux is not available.");
  }
  if (auto status = static_cast<SystemCallError>(answer.results().getStatus());
      status != SystemCallError::kSuccess) {
    refuse(status, options, environment);
  }
  auto flags = agent::kStartPrepare | (options.install ? agent::kStartInstall : 0);
  // Piped input is the command's.
  auto status =
      carry(answer.handles.session.take(), startMessage(flags, {}, {}, environment), terminal);
  if (status) {
    _exit(status);
  }
}

int list(rpc::VmManager::Client &manager) {
  auto answer = manager.isolatedRequest().send().wait();
  if (!answer.ok()) {
    fail("Linux is not available.");
  }
  auto guests = answer.results().getGuests();
  size_t width = 0;
  for (auto guest : guests) {
    width = std::max(width, strlen(guest.getName().cStr()));
  }
  for (auto guest : guests) {
    printf("%-*s  %s%s\n", static_cast<int>(width), guest.getName().cStr(),
           guest.getEnvironment().cStr(), guest.getRunning() ? "  running" : "");
  }
  return 0;
}

int remove(rpc::VmManager::Client &manager, const std::string &name) {
  auto request = manager.removeRequest();
  request.setGuest(name.c_str());
  auto answer = request.send().wait();
  if (!answer.ok()) {
    fail("Linux is not available.");
  }
  switch (static_cast<SystemCallError>(answer.results().getStatus())) {
  case SystemCallError::kSuccess:
    return 0;
  case SystemCallError::kNotFound:
    fail("There is no isolated guest named " + name + ".");
  case SystemCallError::kBusy:
    fail(name + " is in use.");
  default:
    fail(name + " could not be deleted. The log says why.");
  }
}

// Runs the host's commands that the applications of `guest` ask for.
int serve(rpc::VmManager::Client &manager, const std::string &guest) {
  auto request = manager.serveRequest();
  request.setGuest(guest.c_str());
  auto answer = request.send().wait();
  if (!answer.ok() || !answer.handles.commands.valid()) {
    fail("Nothing in " + guest + " waits for a command.");
  }
  serveCommands(answer.handles.commands.take(), profileNamed(answer.results().getProfile().cStr()))
      .join();
  hangUpCommands();
  return 0;
}

void help() {
  printf("usage: linux [--isolated NAME [--host HOST] ...] [--environment NAME]\n");
  printf("             [--desktop PROFILE] [--install] [COMMAND [ARGUMENT ...]]\n");
  printf("       linux [--install] --tool PROGRAM [ARGUMENT ...]\n");
  printf("       linux --list\n");
  printf("       linux --remove NAME\n");
  printf("  run COMMAND in Linux, or a shell without one, and exit with its status\n");
  printf("  --environment NAME  run in image NAME, such as ubuntu:24.04, or system for Linux's "
         "own (debian:13)\n");
  printf("  --install           download the environment without asking, and only that "
         "without COMMAND\n");
  printf("  --isolated NAME     run in a guest of its own, made if there is none, with its own "
         "files and only what you allow NAME\n");
  printf("  --host HOST         let the isolated guest reach HOST, such as example.com or "
         "*.example.com, rather than the network\n");
  printf("  --desktop PROFILE   let programs in Linux run DesktopOS commands with `desktop`, under "
         "sandbox profile PROFILE, such as Inspect\n");
  printf("  --tool PROGRAM      run the installed Linux tool PROGRAM\n");
  printf("  --list              list the isolated guests and those of Linux tools\n");
  printf("  --remove NAME       delete an isolated guest and its files\n");
}
} // namespace

int main(int argc, char *argv[]) {
  // The options, which come before the command.
  Options options;
  auto listing = false;
  std::string removing, serving;
  int first = 1;
  // The value of the option at `first`, after it or after its `=`, or null if it is not `name`.
  std::string value;
  auto takes = [&](const std::string &option, const std::string &name) {
    if (option == name) {
      if (first + 1 >= argc) {
        fail(name + " needs a name.");
      }
      value = argv[++first];
      return true;
    }
    if (option.starts_with(name + "=")) {
      value = option.substr(name.size() + 1);
      return true;
    }
    return false;
  };
  for (; first < argc; ++first) {
    std::string option = argv[first];
    if (option == "--help" || option == "-h") {
      help();
      return 0;
    }
    if (option == "--") {
      ++first;
      break;
    }
    if (option == "--install") {
      options.install = true;
    } else if (option == "--list") {
      listing = true;
    } else if (takes(option, "--environment")) {
      options.environment = value;
    } else if (takes(option, "--isolated")) {
      options.isolated = value;
      if (!applications::isGuestName(value)) {
        fail("A guest's name is up to 32 lower-case letters, digits, dots, hyphens and "
             "underscores, starting with a letter or digit.");
      }
    } else if (takes(option, "--tool")) {
      // What follows is the tool's.
      options.tool = value;
      ++first;
      break;
    } else if (takes(option, "--host")) {
      std::ranges::transform(value, value.begin(), [](unsigned char c) { return tolower(c); });
      if (!network::isHost(value)) {
        fail(value + " is not a host. Give a name such as example.com or *.example.com, or an IPv4 "
                     "address.");
      }
      options.hosts.push_back(value);
    } else if (takes(option, "--desktop")) {
      options.desktop = profileNamed(value);
    } else if (takes(option, "--remove")) {
      removing = value;
    } else if (takes(option, "--serve")) {
      serving = value;
    } else if (option.starts_with("-")) {
      fail("Unknown option " + option + ".");
    } else {
      break;
    }
  }
  options.command.assign(argv + first, argv + argc);
  if (!options.hosts.empty() && options.isolated.empty()) {
    fail("--host needs --isolated.");
  }
  if (!options.tool.empty() && (!options.isolated.empty() || !options.environment.empty())) {
    fail("A Linux tool has its own guest and image.");
  }
  if (!options.tool.empty() && options.desktop) {
    fail("A Linux tool's manifest says which profile its commands have.");
  }
  constexpr size_t kMostHosts = 12;
  if (options.hosts.size() > kMostHosts) {
    fail("Give up to 12 hosts at once. Those allowed before stay allowed.");
  }

  auto opened = base::openService("vms");
  if (!opened.ok()) {
    fail("Linux is not available.");
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::VmManager::kInterfaceId);
  rpc::VmManager::Client manager(transport);
  if (listing) {
    return list(manager);
  }
  if (!removing.empty()) {
    return remove(manager, removing);
  }

  terminal = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
  struct sigaction action = {};
  action.sa_handler = ended;
  sigaction(SIGTERM, &action, nullptr);
  sigaction(SIGHUP, &action, nullptr);
  sigaction(SIGINT, &action, nullptr);
  action.sa_handler = resized;
  action.sa_flags = SA_RESTART;
  sigaction(SIGWINCH, &action, nullptr);
  // The handlers run on a thread of their own: this one waits on the session, not in the C
  // library, and the input thread is done once input ends.
  if (!base::startAttentionThread()) {
    fail("Could not start.");
  }
  if (!serving.empty()) {
    _exit(serve(manager, serving));
  }

  auto answer = ask(manager, options, false);
  if (answer.results().getPrepare()) {
    std::string environment = answer.results().getEnvironment().cStr();
    install(manager, options, environment);
    answer = ask(manager, options, true);
    if (answer.results().getPrepare()) {
      fail(environment + " could not be installed. The log says why.");
    }
  }
  std::vector<std::string> command;
  for (auto argument : answer.results().getCommand()) {
    command.emplace_back(argument.cStr());
  }
  command.insert(command.end(), options.command.begin(), options.command.end());
  auto start = startMessage(
      options.install ? agent::kStartInstall : 0, command, answer.results().getDirectory().cStr(),
      answer.results().getEnvironment().cStr(), answer.results().getAllowed());
  if (answer.handles.commands.valid()) {
    // A tool's is the one its manifest names.
    if (!options.desktop) {
      options.desktop = profileNamed(answer.results().getProfile().cStr());
    }
    serveCommands(answer.handles.commands.take(), std::move(*options.desktop)).detach();
  }
  auto status = carry(answer.handles.session.take(), start, true);
  hangUpCommands();
  _exit(status);
}

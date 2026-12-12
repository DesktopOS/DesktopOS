/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   linux: a command in the Linux guest
 *   Desktop Machines Service
 **********************************************************/
#include "agent.h"
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/signal.h>
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <base/system/time.h>
#include <errno.h>
#include <limits.h>
#include <machines.rpc.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/ioctl.h>
#include <termios.h>
#include <thread>
#include <unistd.h>

// Runs a command in the Linux guest, or a shell with none, and exits as it does. A terminal is
// carried to one the agent makes for the command: its input in raw mode, and its size as it
// changes. Otherwise standard input, output and error are carried as streams. See
// services/machines.md#linux.
//
//   linux [--environment NAME] [--install] [command [argument ...]]
namespace {
using namespace desktop;
using namespace desktop::machines;

ChannelHandle session;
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
  _exit(128 + signal);
}

// Writes a whole message, waiting for room in the channel.
bool send(const std::string &message, PortHandle port) {
  for (;;) {
    auto error = base::channelWrite(session, message.data(), message.size(), nullptr, 0);
    if (error != SystemCallError::kNotReady) {
      return error == SystemCallError::kSuccess;
    }
    if (base::objectWaitAsync(session, port, 0, kSignalWritable | kSignalPeerClosed, kWaitOnce) !=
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
  if (size(rows, columns)) {
    uint8_t message[12] = {};
    uint32_t header[2] = {static_cast<uint32_t>(agent::Type::kResize), 4};
    memcpy(message, header, sizeof(header));
    memcpy(message + 8, &rows, 2);
    memcpy(message + 10, &columns, 2);
    // One message, written whole or not at all, so it never splits another.
    (void)base::channelWrite(session, message, sizeof(message), nullptr, 0);
  }
  errno = saved;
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
      send(agent::Writer(agent::Type::kInputEnd).finish(), port);
      return;
    }
    if (!send(agent::Writer(agent::Type::kInput).bytes(buffer, static_cast<size_t>(count)).finish(),
              port)) {
      return;
    }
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

[[noreturn]] void fail(const char *message) {
  restore();
  fprintf(stderr, "linux: %s\n", message);
  exit(1);
}
} // namespace

int main(int argc, char *argv[]) {
  // The options, which come before the command.
  std::string environmentName;
  uint32_t flags = 0;
  int first = 1;
  for (; first < argc; ++first) {
    std::string option = argv[first];
    if (option == "--help" || option == "-h") {
      printf("usage: linux [--environment NAME] [--install] [COMMAND [ARGUMENT ...]]\n");
      printf("  run COMMAND in Linux, or a shell without one, and exit with its status\n");
      printf("  --environment NAME  run in image NAME, such as ubuntu:24.04, or system for Linux's "
             "own (debian:13)\n");
      printf("  --install           download the environment without asking, and only that "
             "without COMMAND\n");
      return 0;
    }
    if (option == "--") {
      ++first;
      break;
    }
    if (option == "--install") {
      flags |= agent::kStartInstall;
    } else if (option == "--environment" && first + 1 < argc) {
      environmentName = argv[++first];
    } else if (option.starts_with("--environment=")) {
      environmentName = option.substr(strlen("--environment="));
    } else if (option == "--environment") {
      fail("--environment needs a name.");
    } else if (option.starts_with("-")) {
      fail(("Unknown option " + option + ".").c_str());
    } else {
      break;
    }
  }

  auto opened = base::openService("machines");
  if (!opened.ok()) {
    fail("Linux is not available.");
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Machines::kInterfaceId);
  rpc::Machines::Client machines(transport);
  // This directory, which the service shares with Linux where the person allows it, and then
  // names as where the command starts.
  char resolved[PATH_MAX];
  auto request = machines.runRequest();
  request.setDirectory(realpath(".", resolved) ? resolved : "");
  auto answer = request.send().wait();
  if (!answer.ok()) {
    fail("Linux is not available.");
  }
  switch (static_cast<SystemCallError>(answer.results().getStatus())) {
  case SystemCallError::kSuccess:
    break;
  case SystemCallError::kNotFound:
    fail("Linux is not installed.");
  case SystemCallError::kNoCall:
    fail("This computer cannot run virtual machines.");
  default:
    fail("Linux could not start. The log says why.");
  }
  session = answer.handles.session.release();
  std::string directory = answer.results().getDirectory().cStr();

  bool terminal = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
  uint16_t rows = 0, columns = 0;
  if (terminal) {
    size(rows, columns);
  }
  std::vector<std::string> arguments(argv + first, argv + argc);
  std::vector<std::string> environment;
  for (auto *name : {"TERM", "COLORTERM"}) {
    if (auto *value = getenv(name)) {
      environment.push_back(std::string(name) + "=" + value);
    }
  }
  auto start = agent::Writer(agent::Type::kStart)
                   .u32(flags | (terminal ? agent::kStartTerminal : 0))
                   .u16(rows)
                   .u16(columns)
                   .texts(arguments)
                   .texts(environment)
                   .text(directory)
                   .text(environmentName)
                   .finish();
  PortHandle port;
  if (start.empty()) {
    fail("The command is too long.");
  }
  if ((base::portCreate(&port) != SystemCallError::kSuccess) || !send(start, port)) {
    fail("Linux stopped.");
  }

  if (terminal && (tcgetattr(STDIN_FILENO, &original) == 0)) {
    auto changed = original;
    cfmakeraw(&changed);
    raw = tcsetattr(STDIN_FILENO, TCSANOW, &changed) == 0;
  }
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
  std::thread(carryInput).detach();

  // The command's output, until it exits.
  agent::Framer framer;
  std::vector<uint8_t> buffer(65536);
  for (;;) {
    size_t bytes = buffer.size();
    size_t handles = 0;
    auto error = base::channelRead(session, buffer.data(), &bytes, nullptr, &handles);
    if (error == SystemCallError::kNotReady) {
      if (base::objectWaitAsync(session, port, 1, kSignalReady | kSignalPeerClosed, kWaitOnce) !=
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
        _exit((kind == agent::kExitSignal) ? 128 + static_cast<int>(value)
                                           : static_cast<int>(value & 0xff));
      }
    }
    if (malformed) {
      fail("Linux sent a malformed message.");
    }
  }
}

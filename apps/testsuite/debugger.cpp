/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Debugger
 *   Desktop Test Suite
 **********************************************************/
#include "children.h"
#include <algorithm>
#include <arpa/inet.h>
#include <baritem.rpc.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/system/object.h>
#include <base/system/process.h>
#include <chrono>
#include <condition_variable>
#include <crashreporter.rpc.h>
#include <errno.h>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <sys/auxv.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

// lldb-server debugging a child of the suite, driven over the GDB remote protocol on a local
// socket, as a client on another machine drives it over TCP. The child is the suite started with
// --debuggee --input; see ports/lldb/README.md.
//
// The child is the same image as the suite, so its addresses of DebuggeeTarget and DebuggeeResult
// are the suite's moved by however far apart the two images' entry points are; the child's is in
// the auxiliary vector the server reports.
namespace desktop {
int debuggeeChild(bool input);
int testDebugger();
} // namespace desktop

extern char **environ;

// What the debuggee exits with, which the debugger rewrites before letting it finish.
volatile uint32_t DebuggeeResult = 1;

// Where the debugger stops the debuggee.
extern "C" [[gnu::noinline, gnu::used]] int DebuggeeTarget(int value) {
  asm volatile("" ::: "memory");
  return value + 1;
}

namespace desktop {
namespace {

constexpr const char *kServer = "/Desktop/Tools/lldb-server";
constexpr const char *kSuite = "/Desktop/Apps/TestSuite";
constexpr auto kTimeout = std::chrono::seconds(30);

#if defined(__x86_64__)
// lldb's number for the program counter, and the size a breakpoint is set with.
constexpr const char *kProgramCounter = "10";
constexpr int kBreakpointKind = 1;
#elif defined(__aarch64__)
constexpr const char *kProgramCounter = "20";
constexpr int kBreakpointKind = 4;
#endif

// What the debuggee writes on its standard output, which the server forwards in O packets, and
// what it adds when its standard streams are a terminal, as the server's pseudoterminal is.
constexpr const char *kGreeting = "debuggee running";
constexpr const char *kOnTerminal = " on a terminal";

// What the debugger types into the debuggee's standard input: the argument it passes the target.
constexpr const char *kTyped = "41\n";

int report(const char *what) {
  base::logError("Debugger: %s.", what);
  return 1;
}

int report(const char *what, const std::string &reply) {
  base::logError("Debugger: %s (the reply was \"%s\").", what, reply.c_str());
  return 1;
}

std::string hex(uint64_t value, size_t bytes) {
  std::string text;
  char digits[3];
  for (size_t index = 0; index < bytes; ++index) {
    snprintf(digits, sizeof(digits), "%02x", static_cast<unsigned>((value >> (8 * index)) & 0xff));
    text += digits;
  }
  return text;
}

// A little-endian value as the protocol sends register and memory contents.
uint64_t fromHex(const std::string &text) {
  uint64_t value = 0;
  for (size_t index = 0; index + 1 < text.size() && index < 16; index += 2) {
    value |= std::stoull(text.substr(index, 2), nullptr, 16) << (4 * index);
  }
  return value;
}

std::string toHexBytes(const std::string &bytes) {
  std::string text;
  char digits[3];
  for (unsigned char byte : bytes) {
    snprintf(digits, sizeof(digits), "%02x", byte);
    text += digits;
  }
  return text;
}

std::string fromHexBytes(const std::string &text) {
  std::string bytes;
  for (size_t index = 0; index + 1 < text.size(); index += 2) {
    bytes += static_cast<char>(std::stoul(text.substr(index, 2), nullptr, 16));
  }
  return bytes;
}

// The client half of the GDB remote protocol, enough to debug one process: packets framed with a
// checksum, acknowledged until no-ack mode is on, and the inferior's output collected from the O
// packets that arrive while it runs.
class Remote {
public:
  explicit Remote(int socket) : socket_(socket) {}

  bool send(const std::string &payload) {
    unsigned sum = 0;
    for (unsigned char byte : payload) {
      sum += byte;
    }
    char trailer[4];
    snprintf(trailer, sizeof(trailer), "#%02x", sum & 0xff);
    std::string packet = "$" + payload + trailer;
    for (size_t sent = 0; sent < packet.size();) {
      auto result = ::write(socket_, packet.data() + sent, packet.size() - sent);
      if (result <= 0) {
        return false;
      }
      sent += result;
    }
    if (acknowledging_) {
      char ack = 0;
      return readByte(ack) && (ack == '+');
    }
    return true;
  }

  // The next packet that is not output, which is kept in output().
  bool receive(std::string &payload) {
    for (;;) {
      char byte = 0;
      do {
        if (!readByte(byte)) {
          return false;
        }
      } while (byte != '$');

      payload.clear();
      for (;;) {
        if (!readByte(byte)) {
          return false;
        }
        if (byte == '#') {
          break;
        }
        payload += byte;
      }
      char checksum[2];
      if (!readByte(checksum[0]) || !readByte(checksum[1])) {
        return false;
      }
      if (acknowledging_ && (::write(socket_, "+", 1) != 1)) {
        return false;
      }
      if ((payload.size() > 1) && (payload[0] == 'O') && (payload != "OK")) {
        output_ += fromHexBytes(payload.substr(1));
        continue;
      }
      return true;
    }
  }

  std::string transact(const std::string &payload) {
    std::string reply;
    if (!send(payload) || !receive(reply)) {
      return "(no reply)";
    }
    return reply;
  }

  void stopAcknowledging() { acknowledging_ = false; }
  const std::string &output() const { return output_; }

private:
  bool readByte(char &byte) {
    if (buffered_ == used_) {
      pollfd ready = {socket_, POLLIN, 0};
      auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(kTimeout).count();
      if (::poll(&ready, 1, static_cast<int>(timeout)) != 1) {
        return false;
      }
      auto result = ::read(socket_, buffer_, sizeof(buffer_));
      if (result <= 0) {
        return false;
      }
      buffered_ = static_cast<size_t>(result);
      used_ = 0;
    }
    byte = buffer_[used_++];
    return true;
  }

  int socket_;
  bool acknowledging_ = true;
  char buffer_[4096];
  size_t buffered_ = 0;
  size_t used_ = 0;
  std::string output_;
};

// The bytes of a qXfer reply's binary data, after its 'l' or 'm', with the protocol's escapes
// undone:
// '}' followed by a byte XORed with 0x20.
std::string unescaped(const std::string &reply) {
  std::string bytes;
  for (size_t index = 1; index < reply.size(); ++index) {
    if ((reply[index] == '}') && (index + 1 < reply.size())) {
      bytes += static_cast<char>(reply[++index] ^ 0x20);
    } else {
      bytes += reply[index];
    }
  }
  return bytes;
}

// The entry point in an auxiliary vector, or zero.
uintptr_t entryIn(const std::string &vector) {
  constexpr uint64_t kEntry = 9;
  for (size_t at = 0; at + 2 * sizeof(uint64_t) <= vector.size(); at += 2 * sizeof(uint64_t)) {
    uint64_t pair[2];
    memcpy(pair, vector.data() + at, sizeof(pair));
    if (pair[0] == kEntry) {
      return pair[1];
    }
  }
  return 0;
}

// A stop reply for a SIGTRAP: T05, the signal in hex.
bool trapped(const std::string &reply) { return reply.rfind("T05", 0) == 0; }

// The thread a stop reply names, in hex as the protocol gives it.
std::string stoppedThread(const std::string &reply) {
  auto at = reply.find("thread:");
  if (at == std::string::npos) {
    return {};
  }
  at += 7;
  return reply.substr(at, reply.find(';', at) - at);
}

// The debugging session itself, from the stop before the debuggee's first instruction to its exit.
int debug(Remote &remote) {
  int failures = 0;
  if (remote.transact("QStartNoAckMode") != "OK") {
    return report("no-ack mode was refused");
  }
  remote.stopAcknowledging();

  // Stopped before its first instruction, as SIGSTOP would have it: 17 in the protocol's numbering.
  auto reply = remote.transact("?");
  if (reply.rfind("T11", 0) != 0) {
    return report("the debuggee was not reported stopped at its start", reply);
  }

  auto libraries = remote.transact("qXfer:libraries-svr4:read::0,ffff");
  if (libraries.find("/Desktop/Libraries/libbase.so") == std::string::npos) {
    failures += report("the library list did not name libbase.so", libraries);
  }

  // Where the child's image is relative to the suite's, which only the child's entry point says.
  auto vector = remote.transact("qXfer:auxv:read::0,ffff");
  auto entry = vector.empty() ? 0 : entryIn(unescaped(vector));
  if (!entry) {
    return failures + report("the auxiliary vector gave no entry point", vector);
  }
  auto moved = entry - getauxval(AT_ENTRY);

  auto target = reinterpret_cast<uintptr_t>(&DebuggeeTarget) + moved;
  char breakpoint[64];
  snprintf(breakpoint, sizeof(breakpoint), "Z0,%lx,%d", static_cast<unsigned long>(target),
           kBreakpointKind);
  reply = remote.transact(breakpoint);
  if (reply != "OK") {
    return failures + report("setting a breakpoint failed", reply);
  }

  // The debuggee waits for its input before it reaches the breakpoint. The server answers the
  // input with OK as soon as it is written, and the stop follows.
  if (!remote.send("c")) {
    return failures + report("continuing was not sent");
  }
  reply = remote.transact("I" + toHexBytes(kTyped));
  if (reply != "OK") {
    return failures + report("the debuggee's input was refused", reply);
  }
  if (!remote.receive(reply)) {
    reply = "(no reply)";
  }
  if (!trapped(reply) || (reply.find("reason:breakpoint") == std::string::npos)) {
    return failures + report("the debuggee did not stop at the breakpoint", reply);
  }
  auto stopped = stoppedThread(reply);
  reply = remote.transact(std::string("p") + kProgramCounter);
  if (fromHex(reply) != target) {
    failures += report("the program counter was not the breakpoint's address", reply);
  }
  if (remote.output().find(kGreeting) == std::string::npos) {
    failures += report("the debuggee's output was not forwarded", remote.output());
  } else if (remote.output().find(std::string(kGreeting) + kOnTerminal) == std::string::npos) {
    failures += report("the debuggee's streams were not a terminal", remote.output());
  }

  // Both threads, the one blocked in a wait as well, stopped and readable.
  reply = remote.transact("qfThreadInfo");
  if ((reply.size() < 2) || (reply[0] != 'm') || (reply.find(',') == std::string::npos)) {
    failures += report("the debuggee's two threads were not listed", reply);
  } else {
    auto second = reply.substr(reply.find(',') + 1);
    second = second.substr(0, second.find(','));
    if ((remote.transact("Hg" + second) != "OK") ||
        (remote.transact(std::string("p") + kProgramCounter).size() != 16)) {
      failures += report("the waiting thread's registers could not be read");
    }
    remote.transact("Hg" + stopped);
  }

  // Its memory, read and then written.
  auto result = reinterpret_cast<uintptr_t>(&DebuggeeResult) + moved;
  char access[64];
  snprintf(access, sizeof(access), "m%lx,4", static_cast<unsigned long>(result));
  reply = remote.transact(access);
  if (reply != hex(1, 4)) {
    failures += report("reading the debuggee's memory gave the wrong value", reply);
  }
  snprintf(access, sizeof(access), "M%lx,4:%s", static_cast<unsigned long>(result),
           hex(7, 4).c_str());
  if ((reply = remote.transact(access)) != "OK") {
    failures += report("writing the debuggee's memory failed", reply);
  }

  // One instruction past the breakpoint, once it is out of the way.
  breakpoint[0] = 'z';
  if ((reply = remote.transact(breakpoint)) != "OK") {
    failures += report("removing the breakpoint failed", reply);
  }
  // Only the stopped thread steps; the waiting one is blocked in a call, which cannot be stepped
  // until it returns.
  reply = remote.transact("vCont;s:" + stopped);
  if (!trapped(reply) || (reply.find("reason:trace") == std::string::npos)) {
    return failures + report("a single step did not stop with a trace", reply);
  }
  if (fromHex(remote.transact(std::string("p") + kProgramCounter)) == target) {
    failures += report("a single step left the program counter where it was");
  }

  // Run to the end, with the result written above as the exit code.
  reply = remote.transact("c");
  if (reply != "W07") {
    failures += report("the debuggee did not exit with the code written into it", reply);
  }
  return failures;
}
} // namespace

// The debuggee: prints, calls DebuggeeTarget once with a second thread waiting, and exits with
// DebuggeeResult if the call returned what it should. With `input`, the argument is read from
// standard input, as the suite's debugger types it, rather than given.
int debuggeeChild(bool input) {
  std::mutex lock;
  std::condition_variable changed;
  bool finished = false;
  std::thread waiter([&] {
    std::unique_lock held(lock);
    changed.wait(held, [&] { return finished; });
  });

  bool terminal = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
  printf("%s%s\n", kGreeting, terminal ? kOnTerminal : "");
  fflush(stdout);
  int argument = 41;
  if (input && (scanf("%d", &argument) != 1)) {
    argument = 0;
  }
  auto value = DebuggeeTarget(argument);

  {
    std::lock_guard held(lock);
    finished = true;
  }
  changed.notify_one();
  waiter.join();
  return (value == 42) ? static_cast<int>(DebuggeeResult) : 1;
}

namespace {

// Starts lldb-server debugging a debuggee, on a local socket it reaches at descriptor 3, and
// returns the suite's end, or -1.
int startServer(pid_t &server) {
  int sockets[2] = {-1, -1};
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets)) {
    report("socketpair failed");
    return -1;
  }

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, sockets[1], 3);
  const char *arguments[] = {"lldb-server", "gdbserver",  "--fd",    "3",    "--",
                             kSuite,        "--debuggee", "--input", nullptr};
  auto error =
      posix_spawn(&server, kServer, &actions, nullptr, const_cast<char **>(arguments), environ);
  posix_spawn_file_actions_destroy(&actions);
  close(sockets[1]);
  if (error) {
    close(sockets[0]);
    base::logError("Debugger: starting %s failed with %d.", kServer, error);
    return -1;
  }
  return sockets[0];
}

// Whether a process with this ID is still running.
bool running(uint64_t id) {
  ProcessListEntry entry{};
  size_t count = 1;
  return (base::processList(id, &entry, &count) == SystemCallError::kSuccess) && count &&
         (entry.id == id) && (entry.state == ProcessListState::kRunning);
}

// Waits for the server to end, as it does once its client has gone.
int awaitServer(pid_t server) {
  int status = 0;
  auto deadline = std::chrono::steady_clock::now() + kTimeout;
  pid_t ended = 0;
  while (((ended = waitpid(server, &status, WNOHANG)) == 0) &&
         (std::chrono::steady_clock::now() < deadline)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return (ended == server) ? 0 : report("lldb-server did not end when its client went");
}

// A client that goes while the debuggee is stopped, which ends the debuggee with the server rather
// than leaving it to run on.
int disconnect() {
  pid_t server = -1;
  auto socket = startServer(server);
  if (socket < 0) {
    return 1;
  }

  Remote remote(socket);
  auto reply = remote.transact("qProcessInfo");
  close(socket);
  auto at = reply.find("pid:");
  if (at == std::string::npos) {
    return report("qProcessInfo did not name the debuggee", reply) + awaitServer(server);
  }
  auto debuggee = std::stoull(reply.substr(at + 4), nullptr, 16);

  int failures = awaitServer(server);
  auto deadline = std::chrono::steady_clock::now() + kTimeout;
  while (running(debuggee)) {
    if (std::chrono::steady_clock::now() > deadline) {
      return failures + report("the debuggee ran on after its debugger went");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return failures;
}

// The identifier the crash reporter gave the crash of process `id`, once it lists it, or zero.
uint64_t crashOf(rpc::CrashReporter::Client &reporter, uint64_t id) {
  auto deadline = std::chrono::steady_clock::now() + kTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    auto recent = reporter.recentRequest().send().wait();
    for (auto crash : recent.ok() ? recent.results().getCrashes()
                                  : ::capnp::List<::CrashReporter::Summary>::Reader()) {
      if (crash.getProcessId() == id) {
        return crash.getIdentifier();
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return 0;
}

// A crash given to lldb-server from the crash reporter's Debug, which the reporter offers only
// while a Shell watches its bar item, as this test does: the server reports the fault's signal for
// the thread that raised it, lists both threads, refuses to resume the process, and ends it when
// killed. The child is opened as a person's command is, since a child of the suite's own is a
// helper, whose crash the reporter records but neither holds nor offers to debug, which this
// checks first. See services/crashreporter.md#debugging-a-crash and #helpers.
int debugCrash() {
  auto watching = base::openService("bar.crashreporter");
  auto listing = base::openService("crashreporter");
  if (!watching.ok() || !listing.ok()) {
    return report("the crash reporter could not be opened");
  }
  base::rpc::Client itemTransport(watching.handles.service.take(), rpc::BarItem::kInterfaceId);
  rpc::BarItem::Client item(itemTransport);
  base::rpc::Client reporterTransport(listing.handles.service.take(),
                                      rpc::CrashReporter::kInterfaceId);
  rpc::CrashReporter::Client reporter(reporterTransport);

  // Ended once it has been captured, well before an application's hold would end.
  auto helped =
      runTestSuiteChild("--crash", signalledExitCode(SIGSEGV), {}, [&](LaunchedChild &launched) {
        ObjectInfo info{};
        base::objectInfo(launched.process, &info);
        auto identifier = crashOf(reporter, info.id);
        if (!identifier) {
          return report("the crash reporter did not list a helper's crash");
        }
        long code = 0;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while ((base::processGetExitCode(launched.process, &code) == SystemCallError::kNotReady) &&
               (std::chrono::steady_clock::now() < deadline)) {
          std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        if (base::processGetExitCode(launched.process, &code) != SystemCallError::kSuccess) {
          return report("the crash reporter held a helper's crash");
        }
        // The item offers no such entry, so the bar library refuses it before it reaches the
        // service.
        auto request = item.activateRequest();
        auto entry = "debug-" + std::to_string(identifier);
        request.setEntry(entry.c_str());
        auto answered = request.send().wait();
        if (answered.status() != SystemCallError::kNotFound) {
          return report("the crash reporter offered a helper's crash to debug");
        }
        return 0;
      });

  return helped + runTestSuiteChild(
                      "--crash", 128 + SIGKILL, {.opened = true}, [&](LaunchedChild &launched) {
                        ObjectInfo info{};
                        base::objectInfo(launched.process, &info);

                        // Listed once it has been captured, named and written, and held from then
                        // on.
                        auto identifier = crashOf(reporter, info.id);
                        auto deadline = std::chrono::steady_clock::now() + kTimeout;
                        if (!identifier) {
                          return report("the crash reporter did not list the crash");
                        }

                        auto request = item.activateRequest();
                        auto entry = "debug-" + std::to_string(identifier);
                        request.setEntry(entry.c_str());
                        auto answered = request.send().wait();
                        if (!answered.ok() ||
                            (std::string(answered.results().getForm().getIdentifier().cStr()) !=
                             "debugging-" + std::to_string(identifier))) {
                          return report("Debug did not say where the crash is being debugged");
                        }

                        // lldb-server listens once it has taken the crash.
                        sockaddr_in address{};
                        address.sin_family = AF_INET;
                        address.sin_port = htons(1234);
                        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                        int socket = -1;
                        while (std::chrono::steady_clock::now() < deadline) {
                          socket = ::socket(AF_INET, SOCK_STREAM, 0);
                          if (::connect(socket, reinterpret_cast<sockaddr *>(&address),
                                        sizeof(address)) == 0) {
                            break;
                          }
                          close(socket);
                          socket = -1;
                          std::this_thread::sleep_for(std::chrono::milliseconds(50));
                        }
                        if (socket < 0) {
                          return report("lldb-server did not listen for a debugger");
                        }

                        int failures = 0;
                        Remote remote(socket);
                        if (remote.transact("QStartNoAckMode") == "OK") {
                          remote.stopAcknowledging();
                        }
                        auto stop = remote.transact("?");
                        if (stop.rfind("T0b", 0) != 0) {
                          failures += report("the crash was not reported as SIGSEGV", stop);
                        }
                        auto threads = remote.transact("qfThreadInfo");
                        if ((threads.rfind("m", 0) != 0) ||
                            (std::count(threads.begin(), threads.end(), ',') != 1)) {
                          failures += report("the crash's two threads were not listed", threads);
                        }
                        auto resumed = remote.transact("c");
                        if (resumed.rfind("E", 0) != 0) {
                          failures += report("a crashed process was let run on", resumed);
                        }
                        remote.send("k");
                        close(socket);
                        return failures;
                      });
}
} // namespace

int testDebugger() {
  pid_t server = -1;
  auto socket = startServer(server);
  if (socket < 0) {
    return 1;
  }

  Remote remote(socket);
  int failures = debug(remote);
  close(socket);
  failures += awaitServer(server);

  return failures + disconnect() + debugCrash();
}
} // namespace desktop

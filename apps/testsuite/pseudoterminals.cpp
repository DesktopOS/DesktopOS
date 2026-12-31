/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// posix_openpt() and the rest of the X/Open pseudoterminal calls.
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include <atomic>
#include <base/event.h>
#include <base/files.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/pseudoterminal.h>
#include <base/vmar.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char **environ;

// Pseudoterminals through the C library: both ends in this process, and children on the slave end.
// See services/terminal.md#pseudoterminals.
namespace desktop::pseudoterminals_test {
namespace {

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("Pseudoterminals: %s (errno %d).", message, errno);
      ++failures;
    }
    return okay;
  }
};

// Whether a read of `descriptor` would return without waiting, within `milliseconds`.
bool readable(int descriptor, int milliseconds = 0) {
  pollfd waiting = {.fd = descriptor, .events = POLLIN, .revents = 0};
  return (poll(&waiting, 1, milliseconds) == 1) && (waiting.revents & POLLIN);
}

// One read of what is there, or empty if nothing arrives within two seconds.
std::string readSome(int descriptor) {
  if (!readable(descriptor, 2000)) {
    return {};
  }
  char buffer[256];
  auto got = read(descriptor, buffer, sizeof(buffer));
  return (got > 0) ? std::string(buffer, static_cast<size_t>(got)) : std::string();
}

// Everything the master end has buffered.
std::string drain(int master) {
  std::string all;
  while (readable(master, 50)) {
    char buffer[256];
    auto got = read(master, buffer, sizeof(buffer));
    if (got <= 0) {
      break;
    }
    all.append(buffer, static_cast<size_t>(got));
  }
  return all;
}

bool type(int master, std::string_view bytes) {
  return write(master, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size());
}

std::atomic<int> handled{0};
void countSignal(int) { ++handled; }

// A read on its own thread, started before the event that should end it, and its result. The
// reader waits a moment first so the read is waiting by the time the event comes, and the caller
// types a line afterward so a read that the event failed to end still returns.
struct PendingRead {
  explicit PendingRead(int descriptor)
      : thread([this, descriptor] {
          char buffer[64];
          auto got = read(descriptor, buffer, sizeof(buffer));
          error = errno;
          if (got > 0) {
            bytes.assign(buffer, static_cast<size_t>(got));
          }
          result = got;
        }) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }

  void finish(int master) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    if (result == -2) {
      (void)type(master, "\r");
    }
    thread.join();
  }

  std::thread thread;
  std::atomic<long> result{-2};
  int error = 0;
  std::string bytes;
};

// A new pseudoterminal reports what a terminal does, and its window size.
void describes(Checks &checks, int master, int slave) {
  checks.check(isatty(master) && isatty(slave), "an end of a pseudoterminal is not a terminal");
  termios mode{};
  checks.check(!tcgetattr(slave, &mode) && (mode.c_lflag & ICANON) && (mode.c_lflag & ECHO) &&
                   (mode.c_lflag & ISIG),
               "a new pseudoterminal does not edit lines, echo and interrupt");
  termios requested{};
  checks.check(!ioctl(slave, TCGETS, &requested) && (requested.c_lflag == mode.c_lflag) &&
                   (requested.c_iflag == mode.c_iflag),
               "TCGETS did not report the mode tcgetattr did");
  winsize window{};
  checks.check(!ioctl(slave, TIOCGWINSZ, &window) && (window.ws_col == 80) && (window.ws_row == 24),
               "the slave end did not report the size openpty was given");
}

// Canonical editing, echo, end of file and output in the other direction.
void edits(Checks &checks, int master, int slave) {
  checks.check(type(master, "ab"), "typing failed");
  checks.check(!readable(slave, 100), "a partial canonical line was readable");
  checks.check(type(master, "\177c\025de\r"), "typing failed");
  checks.check(readSome(slave) == "de\n", "erase, kill and Enter did not leave the expected line");
  checks.check(drain(master) == "ab\b \bc\b \b\b \bde\r\n", "the master did not read the echo");

  checks.check(type(master, "\4"), "typing failed");
  char byte = 0;
  checks.check(readable(slave, 2000) && (read(slave, &byte, 1) == 0),
               "Ctrl-D on an empty line was not one end of file");
  checks.check(type(master, "x\r") && (readSome(slave) == "x\n"),
               "input did not resume after end of file");
  (void)drain(master);

  checks.check((write(slave, "out\n", 4) == 4) && (drain(master) == "out\r\n"),
               "the master did not read what the slave end wrote, its line ended with a return");

  // Longer than one piece of what is translated, and ending each with a line.
  std::string lines, processed;
  for (int line = 0; line < 1500; ++line) {
    lines += std::to_string(line) + "\n";
    processed += std::to_string(line) + "\r\n";
  }
  checks.check(write(slave, lines.data(), lines.size()) == static_cast<ssize_t>(lines.size()) &&
                   drain(master) == processed,
               "a write of many lines did not reach the master with each ended");

  termios mode{};
  (void)tcgetattr(slave, &mode);
  for (auto flag : {OPOST, ONLCR}) {
    auto plain = mode;
    plain.c_oflag &= ~static_cast<tcflag_t>(flag);
    termios reported{};
    checks.check(!tcsetattr(slave, TCSANOW, &plain) && !tcgetattr(master, &reported) &&
                     reported.c_oflag == plain.c_oflag,
                 "clearing an output flag did not change the mode");
    checks.check(write(slave, "as\nis\n", 6) == 6 && drain(master) == "as\nis\n",
                 "output was processed with an output flag clear");
  }
  checks.check(!tcsetattr(slave, TCSANOW, &mode), "the output flags could not be set");
}

// Raw mode, and typed input carried across a change of mode.
void changesMode(Checks &checks, int master, int slave) {
  termios canonical{};
  (void)tcgetattr(slave, &canonical);
  auto raw = canonical;
  raw.c_lflag &= ~(ICANON | ECHO);
  checks.check(!tcsetattr(slave, TCSANOW, &raw), "raw mode could not be set");
  termios reported{};
  checks.check(!tcgetattr(master, &reported) && !(reported.c_lflag & ICANON),
               "the master end did not report the mode the slave end set");
  checks.check((canonical.c_iflag & ICRNL) && type(master, "y\r") && (readSome(slave) == "y\n"),
               "raw mode did not turn a carriage return into a newline with ICRNL");
  checks.check(drain(master).empty(), "raw mode echoed with echo off");

  // Without ICRNL, as cfmakeraw leaves it, raw mode passes the bytes as typed.
  auto untranslated = raw;
  untranslated.c_iflag &= ~ICRNL;
  checks.check(!tcsetattr(slave, TCSANOW, &untranslated) && !tcgetattr(master, &reported) &&
                   !(reported.c_iflag & ICRNL),
               "clearing ICRNL did not change the mode");
  checks.check(type(master, "y\r\n") && (readSome(slave) == "y\r\n"),
               "raw mode without ICRNL did not pass the bytes as typed");

  checks.check(!ioctl(slave, TCSETS, &canonical) && !tcgetattr(master, &reported) &&
                   (reported.c_lflag & ICANON),
               "canonical mode could not be set with TCSETS");
  checks.check(type(master, "ls\rpa"), "typing failed");
  (void)drain(master);
  checks.check(!tcsetattr(slave, TCSANOW, &raw), "raw mode could not be set");
  checks.check(readSome(slave) == "ls\npa", "input typed ahead did not carry into raw mode");
  checks.check(!tcsetattr(slave, TCSANOW, &canonical), "canonical mode could not be set");
}

// With this process as the terminal's session, a window change and an interrupt end a pending read
// with EINTR after the program's handler, go on with SA_RESTART or when ignored, and the interrupt
// drops what was typed.
void signals(Checks &checks, int master, int slave) {
  checks.check(!tcsetpgrp(master, getpid()), "this process could not be the terminal's session");
  checks.check((tcsetpgrp(master, 1) == -1) && (errno == ESRCH),
               "a process that is not a child became the terminal's session");

  struct sigaction counting{};
  counting.sa_handler = countSignal;
  struct sigaction previousWindow{};
  struct sigaction previousInterrupt{};
  sigaction(SIGWINCH, &counting, &previousWindow);
  sigaction(SIGINT, &counting, &previousInterrupt);

  handled = 0;
  {
    PendingRead pending(slave);
    winsize window = {.ws_row = 30, .ws_col = 100, .ws_xpixel = 0, .ws_ypixel = 0};
    checks.check(!ioctl(master, TIOCSWINSZ, &window), "the master could not set the window size");
    pending.finish(master);
    checks.check((pending.result == -1) && (pending.error == EINTR) && (handled == 1),
                 "a window change did not end a pending read after the handler");
  }
  winsize window{};
  checks.check(!ioctl(slave, TIOCGWINSZ, &window) && (window.ws_col == 100) &&
                   (window.ws_row == 30),
               "the slave end did not report the changed size");

  handled = 0;
  {
    PendingRead pending(slave);
    checks.check(type(master, "lost\3"), "typing failed");
    pending.finish(master);
    checks.check((pending.result == -1) && (pending.error == EINTR) && (handled == 1),
                 "an interrupt did not end a pending read after the handler");
  }
  checks.check(type(master, "kept\r") && (readSome(slave) == "kept\n"),
               "the interrupt did not drop what was typed before it");
  checks.check(drain(master) == "lost^C\r\nkept\r\n", "the interrupt was not echoed");

  // SA_RESTART: the handler runs and the read waits on.
  counting.sa_flags = SA_RESTART;
  sigaction(SIGWINCH, &counting, nullptr);
  handled = 0;
  {
    PendingRead pending(slave);
    window.ws_col = 90;
    (void)ioctl(master, TIOCSWINSZ, &window);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    checks.check(type(master, "on\r"), "typing failed");
    pending.finish(master);
    checks.check((pending.result == 3) && (pending.bytes == "on\n") && (handled == 1),
                 "SA_RESTART did not restart a read a window change ended");
  }

  // Ignored: the read waits on without running anything.
  signal(SIGINT, SIG_IGN);
  {
    PendingRead pending(slave);
    checks.check(type(master, "\3"), "typing failed");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    checks.check(type(master, "still\r"), "typing failed");
    pending.finish(master);
    checks.check((pending.result == 6) && (pending.bytes == "still\n"),
                 "an ignored interrupt ended a read");
  }
  (void)drain(master);

  sigaction(SIGWINCH, &previousWindow, nullptr);
  sigaction(SIGINT, &previousInterrupt, nullptr);
}

// The master end closing is a hang-up for the session, here this process.
void hangsUpSession(Checks &checks, int master) {
  struct sigaction counting{};
  counting.sa_handler = countSignal;
  struct sigaction previous{};
  sigaction(SIGHUP, &counting, &previous);
  handled = 0;
  close(master);

  // A sleep is a blocking call, so the handler runs in it if it has not already.
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  checks.check(handled == 1, "closing the master end did not hang up its session");
  sigaction(SIGHUP, &previous, nullptr);
}

// posix_openpt's name opens the slave end in this process, and stops when nothing has it.
void names(Checks &checks) {
  auto master = posix_openpt(O_RDWR | O_NOCTTY);
  if (!checks.check(master >= 0, "posix_openpt failed")) {
    return;
  }
  const char *named = ptsname(master);
  checks.check(named && !grantpt(master) && !unlockpt(master),
               "the master end had no slave name, or could not be unlocked");
  std::string name = named ? named : "";
  auto slave = open(name.c_str(), O_RDWR | O_NOCTTY);
  if (checks.check(slave >= 0, "the slave name did not open")) {
    checks.check(isatty(slave) && type(master, "n\r") && (readSome(slave) == "n\n"),
                 "the slave end opened by name did not read what was typed");
    close(slave);
  }
  checks.check((open(name.c_str(), O_RDWR) < 0) && (errno == ENOENT),
               "the slave name still opened once nothing had it");
  close(master);
}

// Closing one end is a hangup at the other.
void hangsUp(Checks &checks) {
  int master = -1;
  int slave = -1;
  if (!checks.check(!openpty(&master, &slave, nullptr, nullptr, nullptr), "openpty failed")) {
    return;
  }
  close(master);
  char byte = 0;
  checks.check(read(slave, &byte, 1) == 0, "a read after the master closed was not end of input");
  checks.check((write(slave, "x", 1) == -1) && (errno == EIO),
               "a write after the master closed did not fail with EIO");
  checks.check(readable(slave), "the slave end was not ready after the master closed");
  close(slave);

  if (!checks.check(!openpty(&master, &slave, nullptr, nullptr, nullptr), "openpty failed")) {
    return;
  }
  checks.check(write(slave, "last", 4) == 4, "the slave end could not write");
  close(slave);
  checks.check(drain(master) == "last", "the master lost what the slave end wrote before closing");
  checks.check(readable(master) && (read(master, &byte, 1) == 0),
               "the master did not read end of input once the slave end closed");
  close(master);
}

// A child given the slave end as all three of its streams through posix_spawn, which hands the end
// itself to it. The child checks it has a terminal, reads a line and answers.
void child(Checks &checks) {
  int master = -1;
  int slave = -1;
  winsize window = {.ws_row = 33, .ws_col = 99, .ws_xpixel = 0, .ws_ypixel = 0};
  if (!checks.check(!openpty(&master, &slave, nullptr, nullptr, &window), "openpty failed")) {
    return;
  }

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  for (int stream = 0; stream < 3; ++stream) {
    posix_spawn_file_actions_adddup2(&actions, slave, stream);
  }
  const char *arguments[] = {"TestSuite", "--pseudoterminal-child", nullptr};
  pid_t pid = -1;
  auto error = posix_spawn(&pid, "/Desktop/Apps/TestSuite", &actions, nullptr,
                           const_cast<char **>(arguments), environ);
  posix_spawn_file_actions_destroy(&actions);
  close(slave);
  if (!checks.check(!error, "the child could not be started")) {
    close(master);
    return;
  }

  checks.check(type(master, "hello\r"), "typing failed");
  int status = -1;
  checks.check((waitpid(pid, &status, 0) == pid) && WIFEXITED(status) && !WEXITSTATUS(status),
               "the child on the slave end failed its checks");
  auto output = drain(master);
  checks.check(output.find("got:hello") != std::string::npos,
               "the master did not read the child's answer");
  close(master);
}

// A child made the terminal's session is posted the interrupt character, which by default ends it
// with 130, and a hang-up when the master end closes, 129.
void session(Checks &checks) {
  auto started = [&checks](int &master) {
    int slave = -1;
    if (!checks.check(!openpty(&master, &slave, nullptr, nullptr, nullptr), "openpty failed")) {
      return pid_t{-1};
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    for (int stream = 0; stream < 3; ++stream) {
      posix_spawn_file_actions_adddup2(&actions, slave, stream);
    }
    const char *arguments[] = {"sleep", "100", nullptr};
    pid_t pid = -1;
    auto error = posix_spawn(&pid, "/Desktop/Tools/sleep", &actions, nullptr,
                             const_cast<char **>(arguments), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(slave);
    if (!checks.check(!error && !tcsetpgrp(master, pid), "the child could not be the session")) {
      return pid_t{-1};
    }
    return pid;
  };
  auto ended = [](pid_t pid, int signal) {
    int status = -1;
    return (waitpid(pid, &status, 0) == pid) && WIFSIGNALED(status) && (WTERMSIG(status) == signal);
  };

  int master = -1;
  if (auto pid = started(master); pid > 0) {
    checks.check(type(master, "\3") && ended(pid, SIGINT),
                 "the interrupt character did not end the session with SIGINT");
    close(master);
  }
  if (auto pid = started(master); pid > 0) {
    close(master);
    checks.check(ended(pid, SIGHUP), "closing the master end did not end the session with SIGHUP");
  }
}
// A holder of the slave end can write every byte of the pages, and the master's process may be
// trusted where its own is not. Told the rings hold 2 GB or more than they have room for, and that
// the line being edited is 2 GB long, the master still copies only within the rings and the line.
void boundsScribbles(Checks &checks) {
  int master = -1;
  int slave = -1;
  if (!checks.check(!openpty(&master, &slave, nullptr, nullptr, nullptr), "openpty failed")) {
    return;
  }
  PagesetHandle handle;
  EventHandle event;
  if (checks.check(!base::fileOperations()->ringEnd(slave, &handle, &event),
                   "the slave end gave no pages") &&
      checks.check(fcntl(master, F_SETFL, O_NONBLOCK) == 0, "the master end stayed blocking")) {
    base::Pageset pages(handle);
    base::Event held(event);
    auto size = pages.size();
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
    auto &header = *reinterpret_cast<base::PseudoterminalHeader *>(
        mapping.map(pages, size, MemoryPermissions::kReadWrite));

    std::vector<char> buffer(1024 * 1024);
    header.output.head.store(header.output.tail.load() + 0x80000000u);
    auto got = read(master, buffer.data(), buffer.size());
    checks.check((got > 0) && (got <= static_cast<ssize_t>(base::kTerminalRingSize)),
                 "the master read more than the output ring holds");
    header.output.head.store(header.output.tail.load());

    termios mode{};
    termios raw{};
    if (checks.check(!tcgetattr(slave, &mode), "tcgetattr failed")) {
      raw = mode;
      raw.c_lflag &= ~(ICANON | ECHO);
      checks.check(!tcsetattr(slave, TCSANOW, &raw), "raw mode was refused");
      header.input.tail.store(header.input.head.load() - 0x80000000u);
      checks.check((write(master, buffer.data(), buffer.size()) < 0) && (errno == EAGAIN),
                   "the master typed into an input ring said to be more than full");
      header.input.tail.store(header.input.head.load());
      checks.check(!tcsetattr(slave, TCSANOW, &mode), "canonical mode was refused");
    }

    header.line.length.store(0x80000000u);
    checks.check(type(master, "\177\025ok\r") && (readSome(slave) == "ok\n"),
                 "erasing a line said to be 2 GB long did not leave the next line whole");
    drain(master);
  }
  close(master);
  close(slave);
}
} // namespace
} // namespace desktop::pseudoterminals_test

int usePseudoterminals() {
  using namespace desktop::pseudoterminals_test;
  Checks checks;
  int master = -1;
  int slave = -1;
  winsize window = {.ws_row = 24, .ws_col = 80, .ws_xpixel = 0, .ws_ypixel = 0};
  if (!checks.check(!openpty(&master, &slave, nullptr, nullptr, &window), "openpty failed")) {
    return checks.failures;
  }
  describes(checks, master, slave);
  edits(checks, master, slave);
  changesMode(checks, master, slave);
  signals(checks, master, slave);
  hangsUpSession(checks, master);
  close(slave);
  names(checks);
  hangsUp(checks);
  child(checks);
  session(checks);
  boundsScribbles(checks);
  return checks.failures;
}

// Run by usePseudoterminals with the slave end as its streams. Failures go to the log; the count is
// the exit status.
int pseudoterminalChild() {
  int failures = 0;
  termios mode{};
  winsize window{};
  if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO) || !isatty(STDERR_FILENO) ||
      tcgetattr(STDIN_FILENO, &mode) || !(mode.c_lflag & ICANON)) {
    desktop::base::logError("Pseudoterminal child: its streams are not a canonical terminal.");
    ++failures;
  }
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &window) || (window.ws_col != 99) || (window.ws_row != 33)) {
    desktop::base::logError("Pseudoterminal child: the window is %ux%u.", window.ws_col,
                            window.ws_row);
    ++failures;
  }
  auto tty = open("/dev/tty", O_RDWR);
  if ((tty < 0) || !isatty(tty)) {
    desktop::base::logError("Pseudoterminal child: /dev/tty did not open its terminal.");
    ++failures;
  }
  if (tty >= 0) {
    close(tty);
  }

  char line[64] = {};
  auto got = read(STDIN_FILENO, line, sizeof(line) - 1);
  if ((got != 6) || strcmp(line, "hello\n")) {
    desktop::base::logError("Pseudoterminal child: read %ld bytes.", static_cast<long>(got));
    ++failures;
  }
  dprintf(STDOUT_FILENO, "got:hello\n");
  return failures;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guests
 *   Desktop Test Suite
 **********************************************************/
#include <base/log.h>
#include <fcntl.h>
#include <pty.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>
#if defined(__x86_64__)
#include <cpuid.h>
#endif

// Virtual machines, which GuestTest (apps/guesttest) runs: this starts it and waits for it. Then
// Linux, which `linux` runs (services/machines.md).
namespace desktop {
int testGuests();
int testLinux();
int fuzzGuests(const std::string &seed, const std::string &guests);

namespace {
int runGuestTest(std::vector<std::string> arguments, int seconds) {
  arguments.insert(arguments.begin(), "GuestTest");
  std::vector<char *> pointers;
  for (auto &argument : arguments) {
    pointers.push_back(argument.data());
  }
  pointers.push_back(nullptr);

  pid_t pid = 0;
  char *environment[] = {nullptr};
  if (posix_spawn(&pid, "/Desktop/Apps/GuestTest", nullptr, nullptr, pointers.data(),
                  environment)) {
    base::logError("Guests: GuestTest could not be started.");
    return 1;
  }

  int status = 0;
  for (int waited = 0; waited < seconds * 100; ++waited) {
    if (waitpid(pid, &status, WNOHANG) == pid) {
      if (!WIFEXITED(status)) {
        base::logError("Guests: GuestTest ended with status %#x.", status);
        return 1;
      }
      return WEXITSTATUS(status);
    }
    usleep(10'000);
  }

  base::logError("Guests: GuestTest did not finish.");
  (void)kill(pid, SIGKILL);
  (void)waitpid(pid, &status, 0);
  return 1;
}

// Whether this is QEMU's emulated processor, which runs guests reliably only alone
// (kernel/guests.md#testing).
bool emulatedWithOthers() {
#if defined(__x86_64__)
  unsigned leaf = 0, vendor[3] = {};
  __cpuid(0x40000000, leaf, vendor[0], vendor[1], vendor[2]);
  return !memcmp(vendor, "TCGTCGTCGTCG", sizeof(vendor)) &&
         (std::thread::hardware_concurrency() > 1);
#else
  return false;
#endif
}

// Runs `linux` with `arguments` and no input, and returns how it exited, or -1, and what it
// printed. Its streams are pipes, or with `terminal` a pseudoterminal of that size. Its errors go
// to `errors` if given, and otherwise where the suite's do.
int runLinux(std::vector<std::string> arguments, std::string &output, int seconds,
             const winsize *terminal = nullptr, std::string *errors = nullptr) {
  arguments.insert(arguments.begin(), "linux");
  std::vector<char *> pointers;
  for (auto &argument : arguments) {
    pointers.push_back(argument.data());
  }
  pointers.push_back(nullptr);

  // What the child is given as its input and its output, and the end this reads what it prints.
  int given[2] = {-1, -1};
  int printed = -1;
  int complained[2] = {-1, -1};
  if (!terminal && errors && pipe(complained)) {
    return -1;
  }
  if (terminal) {
    int master = -1, slave = -1;
    if (openpty(&master, &slave, nullptr, nullptr, terminal)) {
      return -1;
    }
    given[0] = slave;
    given[1] = dup(slave);
    printed = master;
  } else {
    int input[2], out[2];
    if (pipe(input)) {
      return -1;
    }
    if (pipe(out)) {
      close(input[0]);
      close(input[1]);
      return -1;
    }
    // No input: its write end closes here.
    close(input[1]);
    given[0] = input[0];
    given[1] = out[1];
    printed = out[0];
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, given[0], STDIN_FILENO);
  posix_spawn_file_actions_adddup2(&actions, given[1], STDOUT_FILENO);
  if (terminal) {
    posix_spawn_file_actions_adddup2(&actions, given[1], STDERR_FILENO);
  } else if (errors) {
    posix_spawn_file_actions_adddup2(&actions, complained[1], STDERR_FILENO);
  }
  pid_t pid = 0;
  char *environment[] = {nullptr};
  auto error =
      posix_spawn(&pid, "/Desktop/Tools/linux", &actions, nullptr, pointers.data(), environment);
  posix_spawn_file_actions_destroy(&actions);
  close(given[0]);
  close(given[1]);
  if (complained[1] >= 0) {
    close(complained[1]);
  }
  if (error) {
    close(printed);
    if (complained[0] >= 0) {
      close(complained[0]);
    }
    base::logError("Linux: linux could not be started.");
    return -1;
  }

  (void)fcntl(printed, F_SETFL, O_NONBLOCK);
  if (complained[0] >= 0) {
    (void)fcntl(complained[0], F_SETFL, O_NONBLOCK);
  }
  auto take = [&] {
    char buffer[256];
    ssize_t bytes;
    while ((bytes = read(printed, buffer, sizeof(buffer))) > 0) {
      output.append(buffer, bytes);
    }
    while ((complained[0] >= 0) && ((bytes = read(complained[0], buffer, sizeof(buffer))) > 0)) {
      errors->append(buffer, bytes);
    }
  };
  int status = 0;
  bool ended = false;
  for (int waited = 0; !ended && (waited < seconds * 100); ++waited) {
    take();
    ended = waitpid(pid, &status, WNOHANG) == pid;
    if (!ended) {
      usleep(10'000);
    }
  }
  take();
  close(printed);
  if (complained[0] >= 0) {
    close(complained[0]);
  }
  if (!ended) {
    base::logError("Linux: linux %s did not finish.", arguments[1].c_str());
    (void)kill(pid, SIGKILL);
    (void)waitpid(pid, &status, 0);
    return -1;
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

int expectLinux(std::vector<std::string> arguments, int expected, const char *printed,
                int seconds) {
  std::string output;
  auto status = runLinux(arguments, output, seconds);
  if ((status != expected) || (output != printed)) {
    base::logError("Linux: linux %s exited with %d and printed \"%s\", expecting %d and \"%s\".",
                   arguments[0].c_str(), status, output.c_str(), expected, printed);
    return 1;
  }
  return 0;
}
} // namespace

int testGuests() { return runGuestTest({}, 60); }

int testLinux() {
  if (access("/User/Apps/Linux/Kernel", F_OK)) {
    base::logInfo("Linux: skipped. It is not installed.");
    return 0;
  }
  if (emulatedWithOthers()) {
    base::logInfo("Linux: skipped. QEMU runs guests reliably only with smp=1 on the command line.");
    return 0;
  }
  // The first starts the guest, where the computer can run one.
  std::string output, errors;
  auto status = runLinux({"true"}, output, 120, nullptr, &errors);
  if ((status == 1) && (errors.find("cannot run virtual machines") != std::string::npos)) {
    base::logInfo("Linux: skipped. This machine runs no guests.");
    return 0;
  }
  if ((status != 0) || !output.empty()) {
    base::logError("Linux: linux true exited with %d and printed \"%s%s\", expecting 0 and \"\".",
                   status, output.c_str(), errors.c_str());
    return 1;
  }
  int failures = 0;
  failures += expectLinux({"sh", "-c", "echo $((6 * 7)); exit 3"}, 3, "42\n", 30);
  failures += expectLinux({"missing-command"}, 127, "", 30);

  // On a terminal, the command has one of the same size.
  winsize size = {};
  size.ws_row = 33;
  size.ws_col = 101;
  output.clear();
  status = runLinux({"stty", "size"}, output, 30, &size);
  if ((status != 0) || (output.find("33 101") == std::string::npos)) {
    base::logError("Linux: linux stty size on a terminal exited with %d and printed \"%s\".",
                   status, output.c_str());
    ++failures;
  }
  return failures;
}

// Guests of random code (fuzzing.md#guests).
int fuzzGuests(const std::string &seed, const std::string &guests) {
  return runGuestTest({"random", "--seed", seed, "--guests", guests},
                      60 + 5 * static_cast<int>(std::stoul(guests)));
}
} // namespace desktop

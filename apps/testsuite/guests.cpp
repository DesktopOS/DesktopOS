/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guests
 *   Desktop Test Suite
 **********************************************************/
#include <algorithm>
#include <atomic>
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/process.h>
#include <base/timer.h>
#include <chrono>
#include <fcntl.h>
#include <machines.rpc.h>
#include <optional>
#include <pty.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/statvfs.h>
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
int testLinuxPauses();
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

// The pages of the guest's memory its monitor holds, or -1 when no monitor runs.
int64_t guestPages() {
  ProcessListEntry entries[kMaxProcessListBatch];
  uint64_t after = 0;
  for (;;) {
    size_t count = kMaxProcessListBatch;
    if (base::processList(after, entries, &count) != SystemCallError::kSuccess) {
      return -1;
    }
    for (size_t i = 0; i < count; ++i) {
      if (std::string_view(entries[i].name, entries[i].nameLength) == "Monitor") {
        return static_cast<int64_t>(entries[i].pagesetPages);
      }
    }
    if (count < kMaxProcessListBatch) {
      return -1;
    }
    after = entries[count - 1].id + 1;
  }
}

// Memory Linux frees comes back: a command that fills 256 MiB raises what the monitor holds, and
// once it ends, the free blocks Linux reports bring it down again. Prints how long that took.
int testLinuxMemory() {
  constexpr int64_t kFilled = (int64_t{256} << 20) / 4096;
  std::string output, errors;
  auto before = guestPages();
  auto status = runLinux({"dd", "if=/dev/zero", "of=/dev/null", "bs=268435456", "count=1"}, output,
                         60, nullptr, &errors);
  auto ended = std::chrono::steady_clock::now();
  auto filled = guestPages();
  if ((status != 0) || (before < 0) || (filled < before + kFilled * 3 / 4)) {
    base::logError("Linux: filling 256 MiB exited with %d and took the guest from %lld pages to "
                   "%lld.",
                   status, static_cast<long long>(before), static_cast<long long>(filled));
    return 1;
  }
  for (;;) {
    auto pages = guestPages();
    auto waited = std::chrono::steady_clock::now() - ended;
    if ((pages >= 0) && (pages <= filled - kFilled * 3 / 4)) {
      base::logInfo("Linux: 256 MiB it freed came back in %lld ms, leaving %lld MiB.",
                    static_cast<long long>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(waited).count()),
                    static_cast<long long>(pages * 4096 >> 20));
      return 0;
    }
    if (waited > std::chrono::seconds(60)) {
      base::logError("Linux: 256 MiB it freed did not come back: the guest holds %lld pages, "
                     "having held %lld.",
                     static_cast<long long>(pages), static_cast<long long>(filled));
      return 1;
    }
    usleep(100'000);
  }
}

// What Machines.guests says of the guest it lists first: whether it is paused, the memory Linux
// last said it has, and with `processes` the names of Linux's processes. Nothing if it lists none
// or does not answer within ten seconds.
struct GuestSeen {
  bool paused = false;
  uint64_t total = 0;
  std::vector<std::string> processes;
};

std::optional<GuestSeen> guestSeen(bool processes) {
  base::Executor executor;
  std::optional<GuestSeen> seen;
  auto ask = [&]() -> base::Task {
    auto opened = co_await base::openService(executor, "machines");
    if (opened.ok()) {
      base::rpc::Client transport(executor, opened.handles.service.take(),
                                  rpc::Machines::kInterfaceId);
      rpc::Machines::Client machines(transport);
      transport.start();
      auto request = machines.guestsRequest();
      request.setProcesses(processes);
      auto answer = co_await request.send();
      if (answer.ok() && (answer.results().getGuests().size() > 0)) {
        auto guest = answer.results().getGuests()[0];
        seen = GuestSeen{guest.getPaused(), guest.getTotal(), {}};
        for (auto process : guest.getProcesses()) {
          seen->processes.push_back(process.getName().cStr());
        }
      }
      transport.stop();
    }
    executor.stop();
  };
  auto watchdog = [&]() -> base::Task {
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::seconds(10));
    (void)co_await base::Awaitable(executor, timer.handle());
    executor.stop();
  };
  executor.spawn(watchdog());
  executor.spawn(ask());
  executor.run();
  executor.drain();
  return seen;
}

std::optional<bool> guestPaused() {
  auto seen = guestSeen(false);
  return seen ? std::optional<bool>(seen->paused) : std::nullopt;
}

// Time the host takes from Linux's processors is stolen time to Linux: with twice as many threads
// spinning as the host has processors, a command that keeps one of Linux's busy for two seconds
// leaves the steal column of /proc/stat above zero.
int testLinuxStolenTime() {
  std::atomic<bool> spinning = true;
  std::vector<std::thread> spinners;
  auto processors = std::max<long>(sysconf(_SC_NPROCESSORS_ONLN), 1);
  for (long i = 0; i < processors * 2; ++i) {
    spinners.emplace_back([&spinning] {
      while (spinning.load(std::memory_order_relaxed)) {
      }
    });
  }
  std::string output;
  auto status = runLinux(
      {"sh", "-c", "timeout 2 sh -c 'while :; do :; done'; head -n 1 /proc/stat"}, output, 60);
  spinning = false;
  for (auto &spinner : spinners) {
    spinner.join();
  }

  // cpu user nice system idle iowait irq softirq steal ...
  unsigned long long values[8] = {};
  auto read =
      sscanf(output.c_str(), "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &values[0], &values[1],
             &values[2], &values[3], &values[4], &values[5], &values[6], &values[7]);
  if ((status != 0) || (read != 8) || !values[7]) {
    base::logError("Linux: a busy command on a busy host exited with %d and printed \"%s\", with "
                   "no stolen time.",
                   status, output.c_str());
    return 1;
  }
  base::logInfo("Linux: %llu ms stolen.", values[7] * 10);
  return 0;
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

// Whether Linux lists a process of this name.
bool linuxRuns(const char *name) {
  auto seen = guestSeen(true);
  return seen &&
         (std::find(seen->processes.begin(), seen->processes.end(), name) != seen->processes.end());
}

// `linux` with nothing to read ends when it is told to, as one in a pipeline does with no terminal,
// and Linux hangs up on its command.
int testLinuxTerminated() {
  int input[2];
  if (pipe(input)) {
    return 1;
  }
  close(input[1]);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, input[0], STDIN_FILENO);
  char program[] = "linux", command[] = "sleep", seconds[] = "100";
  char *arguments[] = {program, command, seconds, nullptr};
  char *environment[] = {nullptr};
  pid_t pid = 0;
  auto error = posix_spawn(&pid, "/Desktop/Tools/linux", &actions, nullptr, arguments, environment);
  posix_spawn_file_actions_destroy(&actions);
  close(input[0]);
  if (error) {
    base::logError("Linux: linux could not be started.");
    return 1;
  }
  for (int tries = 0; (tries < 20) && !linuxRuns("sleep"); ++tries) {
    usleep(100'000);
  }

  (void)kill(pid, SIGTERM);
  int status = 0;
  bool ended = false;
  for (int waited = 0; !ended && (waited < 500); ++waited) {
    ended = waitpid(pid, &status, WNOHANG) == pid;
    if (!ended) {
      usleep(10'000);
    }
  }
  if (!ended) {
    base::logError("Linux: linux sleep 100 did not end within 5 s of SIGTERM.");
    (void)kill(pid, SIGKILL);
    (void)waitpid(pid, &status, 0);
    return 1;
  }
  for (int tries = 0; (tries < 50) && linuxRuns("sleep"); ++tries) {
    usleep(100'000);
  }
  if (linuxRuns("sleep")) {
    base::logError("Linux: sleep still ran in Linux 5 s after linux ended.");
    return 1;
  }
  return 0;
}

// Commands run as the computer's user, at home on the disk, and what Linux frees on the disk comes
// back to the user volume once a commit there frees it.
int testLinuxDisk() {
  int failures = 0;
  auto *login = getlogin();
  std::string name = login ? login : "user";
  auto home = "/home/" + name + "\n";
  failures += expectLinux({"id", "-u"}, 0, "1000\n", 30);
  failures += expectLinux({"id", "-un"}, 0, (name + "\n").c_str(), 30);
  failures += expectLinux({"sh", "-c", "pwd; echo $HOME"}, 0, (home + home).c_str(), 30);
  failures +=
      expectLinux({"sh", "-c", "df -P ~ | tail -n 1 | cut -d ' ' -f 1"}, 0, "/dev/vda\n", 30);

  // 16 MiB written and synced, then removed and synced: the test volume has little more free.
  constexpr long long kWritten = 16;
  auto free = [] {
    struct statvfs volume = {};
    sync();
    return statvfs("/User", &volume)
               ? -1LL
               : static_cast<long long>(volume.f_bavail * volume.f_frsize >> 20);
  };
  std::string output;
  auto status = runLinux(
      {"sh", "-c", "dd if=/dev/urandom of=written bs=1M count=16 2>/dev/null && sync"}, output, 60);
  auto written = free();
  status = status ? status : runLinux({"sh", "-c", "rm written && sync"}, output, 60);
  auto freed = free();
  for (int tries = 0; (tries < 50) && (freed - written < kWritten * 3 / 4); ++tries) {
    usleep(100'000);
    freed = free();
  }
  if (status || (written < 0) || (freed - written < kWritten * 3 / 4)) {
    base::logError("Linux: writing and removing %lld MiB exited with %d, and /User had %lld MiB "
                   "free before removing and %lld MiB after.",
                   kWritten, status, written, freed);
    ++failures;
  }
  return failures;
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
  failures += testLinuxDisk();
  failures += testLinuxMemory();
  failures += testLinuxStolenTime();
  failures += testLinuxTerminated();

  // The agent is among Linux's processes, and Linux's kernel threads are not.
  auto seen = guestSeen(true);
  if (!seen ||
      std::find(seen->processes.begin(), seen->processes.end(), "agent") == seen->processes.end() ||
      std::find(seen->processes.begin(), seen->processes.end(), "kthreadd") !=
          seen->processes.end()) {
    base::logError("Linux: Machines.guests listed %zu of the guest's processes, without the agent "
                   "or with the kernel's threads.",
                   seen ? seen->processes.size() : size_t{0});
    ++failures;
  }
  return failures;
}

// The guest pauses once it has run no command for a while, and the next command resumes it with the
// time of day. Late in the run, after `linux`, so that most of that while has passed.
int testLinuxPauses() {
  if (guestPages() < 0) {
    base::logInfo("Linux pausing: skipped. No guest runs.");
    return 0;
  }
  auto started = std::chrono::steady_clock::now();
  for (;;) {
    auto paused = guestPaused();
    if (!paused) {
      base::logError("Linux: Machines.guests did not list the guest.");
      return 1;
    }
    if (*paused) {
      break;
    }
    if (std::chrono::steady_clock::now() - started > std::chrono::minutes(2)) {
      base::logError("Linux: the guest did not pause.");
      return 1;
    }
    sleep(1);
  }
  base::logInfo("Linux: paused, holding %lld MiB.",
                static_cast<long long>(guestPages() * 4096 >> 20));
  auto seen = guestSeen(false);
  if (!seen || (seen->total == 0)) {
    base::logError("Linux: Machines.guests gave a paused guest no memory figures from Linux.");
    return 1;
  }

  std::string output;
  auto status = runLinux({"date", "+%s"}, output, 30);
  auto now = static_cast<long long>(time(nullptr));
  auto paused = guestPaused();
  auto told = strtoll(output.c_str(), nullptr, 10);
  if ((status != 0) || !paused || *paused || (told < now - 2) || (told > now + 2)) {
    base::logError("Linux: linux date +%%s on a paused guest exited with %d and printed \"%s\" at "
                   "%lld, and the guest is %s.",
                   status, output.c_str(), now,
                   !paused ? "not listed" : (*paused ? "still paused" : "running"));
    return 1;
  }
  return 0;
}

// Guests of random code (fuzzing.md#guests).
int fuzzGuests(const std::string &seed, const std::string &guests) {
  return runGuestTest({"random", "--seed", seed, "--guests", guests},
                      60 + 5 * static_cast<int>(std::stoul(guests)));
}
} // namespace desktop

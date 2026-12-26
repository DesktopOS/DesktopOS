/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guests
 *   Desktop Test Suite
 **********************************************************/
#include "peripheral.h"
#include <algorithm>
#include <applications/identity.h>
#include <arpa/inet.h>
#include <atomic>
#include <automation/automation.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pathwatch.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/process.h>
#include <base/system/system.h>
#include <base/timer.h>
#include <chrono>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <net/if.h>
#include <netinet/in.h>
#include <open.rpc.h>
#include <openssl/evp.h>
#include <optional>
#include <poll.h>
#include <pty.h>
#include <settings/registry.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <vms.rpc.h>
#include <window.rpc.h>
#if defined(__x86_64__)
#include <cpuid.h>
#endif

// Virtual machines, which GuestTest (apps/guesttest) runs: this starts it and waits for it. Then
// Linux, which `linux` runs (services/vms.md).
namespace desktop {
int testGuests();
int testLinux();
int testLinuxPauses();
int testLinuxRestarted();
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

// Runs `linux` with `arguments` and no input in `directory`, and returns how it exited, or -1, and
// what it printed. The command runs in Linux's own userland unless the arguments start with an
// option; or with `program`, that is run in place of `linux`. Its streams are pipes, or with
// `terminal` a pseudoterminal of that size. Its errors go to `errors` if given, and otherwise where
// the suite's do. The root, where it runs unless told, is no folder to share, so no sheet asks.
int runLinux(std::vector<std::string> arguments, std::string &output, int seconds,
             const winsize *terminal = nullptr, std::string *errors = nullptr,
             const std::string &directory = "/", const std::string &program = {}) {
  if (program.empty() && (arguments.empty() || !arguments[0].starts_with("-"))) {
    arguments.insert(arguments.begin(), {"--environment", "system"});
  }
  arguments.insert(arguments.begin(), program.empty() ? "linux" : program);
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
  posix_spawn_file_actions_addchdir(&actions, directory.c_str());
  posix_spawn_file_actions_adddup2(&actions, given[0], STDIN_FILENO);
  posix_spawn_file_actions_adddup2(&actions, given[1], STDOUT_FILENO);
  if (terminal) {
    posix_spawn_file_actions_adddup2(&actions, given[1], STDERR_FILENO);
  } else if (errors) {
    posix_spawn_file_actions_adddup2(&actions, complained[1], STDERR_FILENO);
  }
  pid_t pid = 0;
  char *environment[] = {nullptr};
  auto error = posix_spawn(&pid, program.empty() ? "/Desktop/Tools/linux" : program.c_str(),
                           &actions, nullptr, pointers.data(), environment);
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
    std::string command;
    for (const auto &argument : arguments) {
      command += (command.empty() ? "" : " ") + argument;
    }
    base::logError("Linux: %s did not finish.", command.c_str());
    (void)kill(pid, SIGKILL);
    (void)waitpid(pid, &status, 0);
    return -1;
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// Where Linux is saved when it goes unused (vmmanager.h's kGuestState).
constexpr char kGuestState[] = "/User/State/Linux/Guest.state";

// The process of this name, as the process list has it, if one runs.
std::optional<ProcessListEntry> processNamed(std::string_view name) {
  ProcessListEntry entries[kMaxProcessListBatch];
  uint64_t after = 0;
  for (;;) {
    size_t count = kMaxProcessListBatch;
    if (base::processList(after, entries, &count) != SystemCallError::kSuccess) {
      return std::nullopt;
    }
    for (size_t i = 0; i < count; ++i) {
      if (std::string_view(entries[i].name, entries[i].nameLength) == name) {
        return entries[i];
      }
    }
    if (count < kMaxProcessListBatch) {
      return std::nullopt;
    }
    after = entries[count - 1].id + 1;
  }
}

// The worker the guest runs in, if one runs.
std::optional<ProcessListEntry> guestWorker() { return processNamed("VmWorker"); }

// The pages of the guest's memory its worker holds, or -1 when no worker runs.
int64_t guestPages() {
  auto worker = guestWorker();
  return worker ? static_cast<int64_t>(worker->pagesetPages) : -1;
}

// Memory Linux frees comes back: a command that fills 256 MB raises what the worker holds, by less
// where Linux has free memory the worker holds already, and once it ends, the free blocks Linux
// reports bring it down again by most of that. Prints how long that took.
int testLinuxMemory() {
  constexpr int64_t kFilled = (int64_t{256} << 20) / 4096;
  std::string output, errors;
  auto before = guestPages();
  auto status = runLinux({"dd", "if=/dev/zero", "of=/dev/null", "bs=268435456", "count=1"}, output,
                         60, nullptr, &errors);
  auto ended = std::chrono::steady_clock::now();
  auto filled = guestPages();
  if ((status != 0) || (before < 0) || (filled < before + kFilled / 2)) {
    base::logError("Linux: filling 256 MB exited with %d and took the guest from %lld pages to "
                   "%lld.",
                   status, static_cast<long long>(before), static_cast<long long>(filled));
    return 1;
  }
  for (;;) {
    auto pages = guestPages();
    auto waited = std::chrono::steady_clock::now() - ended;
    if ((pages >= 0) && (pages <= filled - (filled - before) * 3 / 4)) {
      base::logInfo("Linux: 256 MB it freed came back in %lld ms, taking the guest from %lld MB to "
                    "%lld MB, and it held %lld MB before.",
                    static_cast<long long>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(waited).count()),
                    static_cast<long long>(filled * 4096 >> 20),
                    static_cast<long long>(pages * 4096 >> 20),
                    static_cast<long long>(before * 4096 >> 20));
      return 0;
    }
    if (waited > std::chrono::seconds(60)) {
      base::logError("Linux: 256 MB it freed did not come back: the guest holds %lld pages, "
                     "having held %lld, and %lld before.",
                     static_cast<long long>(pages), static_cast<long long>(filled),
                     static_cast<long long>(before));
      return 1;
    }
    usleep(100'000);
  }
}

int expectLinux(std::vector<std::string> arguments, int expected, const char *printed, int seconds,
                const std::string &directory = "/");

// The memory the guest grew to in testLinuxGrowth, which it gives back as it pauses; zero when it
// did not grow.
uint64_t grownTo = 0;

// What VmManager.guests says of the guest it lists first: whether it is paused, its memory and the
// most it may grow to, the memory Linux last said it has, and with `processes` the names of Linux's
// processes. Nothing if it lists none or does not answer within ten seconds.
struct GuestSeen {
  bool paused = false;
  uint64_t bytes = 0;
  uint64_t most = 0;
  uint64_t total = 0;
  std::vector<std::string> processes;
};

std::optional<GuestSeen> guestSeen(bool processes) {
  base::Executor executor;
  std::optional<GuestSeen> seen;
  auto ask = [&]() -> base::Task {
    auto opened = co_await base::openService(executor, "vms");
    if (opened.ok()) {
      base::rpc::Client transport(executor, opened.handles.service.take(),
                                  rpc::VmManager::kInterfaceId);
      rpc::VmManager::Client manager(transport);
      transport.start();
      auto request = manager.guestsRequest();
      request.setProcesses(processes);
      auto answer = co_await request.send();
      if (answer.ok() && (answer.results().getGuests().size() > 0)) {
        auto guest = answer.results().getGuests()[0];
        seen =
            GuestSeen{guest.getPaused(), guest.getBytes(), guest.getMost(), guest.getTotal(), {}};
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

// The computer's memory, and as much of it as is free or could be taken back at once.
struct ComputerMemory {
  uint64_t total = 0;
  uint64_t available = 0;
};

ComputerMemory computerMemory() {
  SystemMemoryInfo info = {};
  if (base::systemMemoryInfo(&info) != SystemCallError::kSuccess) {
    return {};
  }
  return {info.totalPages * info.pageSize, info.availablePages * info.pageSize};
}

// Whether the computer has the memory for Linux to grow by enough to see.
bool roomToGrow() { return computerMemory().total > uint64_t{3} << 30; }

// Linux runs short with the computer: with all but 1 GB of the computer's memory in use by a
// program outside Linux, dd in Linux fills more than is left with what does not compress. Linux
// kills dd, rather than the computer the worker, with every other program in Linux. `when` says
// what came before.
int testLinuxShortage(const char *when) {
  auto computer = computerMemory();
  auto worker = guestWorker();
  if (!roomToGrow() || !worker) {
    base::logInfo("Linux running short %s: skipped. The computer has %llu MB.", when,
                  static_cast<unsigned long long>(computer.total >> 20));
    return 0;
  }
  auto failures = expectLinux({"sh", "-c", "echo kept > /tmp/shortage"}, 0, "", 30);

  // What a command before this filled is the computer's again.
  for (int tries = 0; (tries < 300) && (guestPages() > (int64_t{1} << 30) / 4096); ++tries) {
    usleep(100'000);
  }

  // Numbers that do not compress, so that each page keeps its frame.
  constexpr uint64_t kLeft = uint64_t{1} << 30;
  auto size = computerMemory().available;
  size = (size > kLeft) ? size - kLeft : 0;
  auto *taken = static_cast<uint64_t *>(
      mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  if (!size || (taken == MAP_FAILED)) {
    base::logError("Linux: %llu MB of the computer's memory could not be taken.",
                   static_cast<unsigned long long>(size >> 20));
    return failures + 1;
  }
  uint64_t number = 88172645463325252;
  for (size_t i = 0; i < size / sizeof(uint64_t); ++i) {
    number ^= number << 13;
    number ^= number >> 7;
    number ^= number << 17;
    taken[i] = number;
  }

  // What Linux grew to before and does not use, its worker takes back, down to what the computer
  // can let it fill, or what it started with.
  constexpr uint64_t kStart = uint64_t{1} << 30; // vmmanager.cpp's kStartMemory
  auto began = std::chrono::steady_clock::now();
  auto seen = guestSeen(false);
  for (;;) {
    auto held = static_cast<uint64_t>(std::max<int64_t>(guestPages(), 0)) * 4096;
    auto untouched = seen ? seen->bytes - std::min(seen->bytes, held) : 0;
    auto available = computerMemory().available;
    auto waited = std::chrono::steady_clock::now() - began;
    if (!seen || (seen->bytes <= kStart) || (untouched + (computer.total / 32) <= available)) {
      base::logInfo("Linux: running short %s, the guest has %llu MB, %llu of them untouched, and "
                    "the computer %llu after %lld ms.",
                    when, static_cast<unsigned long long>(seen ? seen->bytes >> 20 : 0),
                    static_cast<unsigned long long>(untouched >> 20),
                    static_cast<unsigned long long>(available >> 20),
                    static_cast<long long>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(waited).count()));
      break;
    }
    if (waited > std::chrono::seconds(40)) {
      base::logError("Linux: the guest kept %llu MB it had not touched, with %llu MB left.",
                     static_cast<unsigned long long>(untouched >> 20),
                     static_cast<unsigned long long>(available >> 20));
      (void)munmap(taken, size);
      return failures + 1;
    }
    usleep(250'000);
    seen = guestSeen(false);
  }

  // Nearly 2 GB, which is all one read gives, of random numbers: Linux would compress zeroes into
  // zram for nothing.
  std::string output, errors;
  auto started = std::chrono::steady_clock::now();
  auto status = runLinux({"dd", "if=/dev/urandom", "of=/dev/null", "bs=1920M", "count=1"}, output,
                         120, nullptr, &errors);
  auto waited = std::chrono::steady_clock::now() - started;
  auto available = computerMemory().available;
  auto grown = guestSeen(false);
  (void)munmap(taken, size);
  base::logInfo(
      "Linux: running short %s, with %llu MB taken, dd exited with %d in %lld ms, the guest went "
      "from %llu MB to %llu and the computer had %llu MB available.",
      when, static_cast<unsigned long long>(size >> 20), status,
      static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(waited).count()),
      static_cast<unsigned long long>(seen ? seen->bytes >> 20 : 0),
      static_cast<unsigned long long>(grown ? grown->bytes >> 20 : 0),
      static_cast<unsigned long long>(available >> 20));
  if (status != 128 + SIGKILL) {
    base::logError("Linux: dd, filling more memory than the computer had, exited with %d and "
                   "printed \"%s\", and was to be killed.",
                   status, errors.c_str());
    ++failures;
  }
  auto after = guestWorker();
  if (!after || (after->id != worker->id)) {
    base::logError("Linux: the guest ended as the computer ran short of memory.");
    return failures + 1;
  }
  return failures + expectLinux({"cat", "/tmp/shortage"}, 0, "kept\n", 60);
}

// Linux grows as fast as a program fills memory: dd, filling one buffer nearly as large as the
// memory Linux may have, has it plug more in several times over within a second or two, and is not
// killed meanwhile. Only where the computer has that much to spare, as one of 2 GB does not: run
// with --memory 4G.
int testLinuxGrowth() {
  auto seen = guestSeen(false);
  if (!seen || !seen->total) {
    base::logError("Linux: VmManager.guests gave no memory figures for the guest.");
    return 1;
  }
  // Nearly 2 GB at most, which is all one read gives.
  constexpr uint64_t kLeast = uint64_t{256} << 20;
  auto bytes = std::min(seen->most - kLeast, uint64_t{1792} << 20);
  if (!roomToGrow() || (bytes < seen->bytes + kLeast)) {
    base::logInfo("Linux growing: skipped. The guest has %llu MB and may have %llu.",
                  static_cast<unsigned long long>(seen->bytes >> 20),
                  static_cast<unsigned long long>(seen->most >> 20));
    return 0;
  }
  std::string output, errors;
  auto status =
      runLinux({"dd", "if=/dev/zero", "of=/dev/null", "bs=" + std::to_string(bytes), "count=1"},
               output, 120, nullptr, &errors);
  auto grown = guestSeen(false);
  if ((status != 0) || !grown || (grown->bytes <= seen->bytes)) {
    base::logError("Linux: filling %llu MB exited with %d, printing \"%s\", and the guest went "
                   "from %llu MB to %llu.",
                   static_cast<unsigned long long>(bytes >> 20), status, errors.c_str(),
                   static_cast<unsigned long long>(seen->bytes >> 20),
                   static_cast<unsigned long long>(grown ? grown->bytes >> 20 : 0));
    return 1;
  }
  grownTo = grown->bytes;
  base::logInfo("Linux: grew from %llu MB to %llu MB of %llu.",
                static_cast<unsigned long long>(seen->bytes >> 20),
                static_cast<unsigned long long>(grown->bytes >> 20),
                static_cast<unsigned long long>(grown->most >> 20));
  return 0;
}

// Time the host takes from Linux's processors is stolen time to Linux: with twice as many threads
// spinning as the host has processors, a command that keeps one of Linux's busy for two seconds
// adds to the steal column of /proc/stat. `total` is what the column held at the last look, which
// it is not below, and is given what it holds after.
int testLinuxStolenTime(unsigned long long &total) {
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
  auto status = runLinux({"sh", "-c",
                          "head -n 1 /proc/stat; timeout 2 sh -c 'while :; do :; done'; "
                          "head -n 1 /proc/stat"},
                         output, 60);
  spinning = false;
  for (auto &spinner : spinners) {
    spinner.join();
  }

  // Hundredths of a second, a line each: cpu user nice system idle iowait irq softirq steal ...
  unsigned long long before = 0, after = 0;
  auto read = sscanf(output.c_str(),
                     "cpu %*u %*u %*u %*u %*u %*u %*u %llu %*[^\n] "
                     "cpu %*u %*u %*u %*u %*u %*u %*u %llu",
                     &before, &after);
  if ((status != 0) || (read != 2) || (before < total) || (after <= before)) {
    base::logError("Linux: a busy command on a busy host exited with %d and printed \"%s\", and "
                   "stolen time had reached %llu before it.",
                   status, output.c_str(), total);
    return 1;
  }
  base::logInfo("Linux: %llu ms stolen.", (after - before) * 10);
  total = after;
  return 0;
}

int expectLinux(std::vector<std::string> arguments, int expected, const char *printed, int seconds,
                const std::string &directory) {
  std::string output;
  auto status = runLinux(arguments, output, seconds, nullptr, nullptr, directory);
  if ((status != expected) || (output != printed)) {
    std::string command;
    for (const auto &argument : arguments) {
      command += (command.empty() ? "" : " ") + argument;
    }
    base::logError("Linux: linux %s exited with %d and printed \"%s\", expecting %d and \"%s\".",
                   command.c_str(), status, output.c_str(), expected, printed);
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

// Starts `linux` with nothing to read, as one in a pipeline has no terminal, and tells it to end
// once `runs` says that what it started runs, `what`, which is to end with it.
int expectTerminated(std::vector<std::string> arguments, const char *what,
                     const std::function<bool()> &runs) {
  int input[2];
  if (pipe(input)) {
    return 1;
  }
  close(input[1]);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, input[0], STDIN_FILENO);
  arguments.insert(arguments.begin(), "linux");
  std::vector<char *> pointers;
  for (auto &argument : arguments) {
    pointers.push_back(argument.data());
  }
  pointers.push_back(nullptr);
  char *environment[] = {nullptr};
  pid_t pid = 0;
  auto error =
      posix_spawn(&pid, "/Desktop/Tools/linux", &actions, nullptr, pointers.data(), environment);
  posix_spawn_file_actions_destroy(&actions);
  close(input[0]);
  if (error) {
    base::logError("Linux: linux could not be started.");
    return 1;
  }
  auto started = false;
  for (int tries = 0; !started && (tries < 50); ++tries) {
    usleep(100'000);
    started = runs();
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
    base::logError("Linux: linux did not end within 5 s of SIGTERM as it ran %s.", what);
    (void)kill(pid, SIGKILL);
    (void)waitpid(pid, &status, 0);
    return 1;
  }
  if (!started) {
    base::logError("Linux: %s did not start within 5 s.", what);
    return 1;
  }
  for (int tries = 0; (tries < 50) && runs(); ++tries) {
    usleep(100'000);
  }
  if (runs()) {
    base::logError("Linux: %s still ran 5 s after linux ended.", what);
    return 1;
  }
  return 0;
}

int testLinuxTerminated() {
  return expectTerminated({"--environment", "system", "sleep", "100"}, "sleep in Linux",
                          [] { return linuxRuns("sleep"); });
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

  // 16 MB written and synced, then removed and synced: the test volume has little more free.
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
    base::logError("Linux: writing and removing %lld MB exited with %d, and /User had %lld MB "
                   "free before removing and %lld MB after.",
                   kWritten, status, written, freed);
    ++failures;
  }
  return failures;
}
std::string readFile(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool writeFile(const std::string &path, const std::string &bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  return bool(out.flush());
}

// What the Policy service keeps of the folders and the network Linux was allowed and refused, as
// its folder sheet keeps them. The suite writes it, as only a program seeing the whole namespace
// may, so no sheet asks. See services/policy.md#linux.
const std::string kApprovals = "/User/State/Policy/Approvals.json";
const std::string kShared = "/User/Home/LinuxShared";
const std::string kReadOnly = "/User/Home/LinuxReadOnly";
const std::string kDeclined = "/User/Home/LinuxDeclined";
const std::string kLater = "/User/Home/LinuxLater";
const std::string kAlone = "/User/Home/LinuxAlone";

// The isolated guests the suite makes, and the answers of each: the first has kAlone and one host
// of the internet, and the second and third have nothing.
const std::string kIsolated[] = {"suite-alone", "suite-second", "suite-third"};
const std::string kIsolatedState = "/User/State/VmManager/Isolated";

// The Linux tool the suite installs, which is allowed kAlone and one host of the internet.
const std::string kTool = "/User/Apps/SuiteTool";
const std::string kToolProgram = kTool + "/SuiteTool";
// kAlone, as a manifest names a folder in the home directory.
const std::string kToolFolder = "/Home/LinuxAlone";
const std::string kToolState = "/User/State/VmManager/Tools/SuiteTool";

// Runs a command of the host's as a program of one of Linux's applications does.
const std::string kAsApplication = "DESKTOP_COMMAND=4294967294 desktop ";

// Shares kShared to change and kReadOnly to read, each holding a file, and refuses kDeclined, a git
// work tree, for as long as it lives, putting back what was kept before. kLater, a git work tree
// too, is allowed once Linux runs. Linux may reach the local network and not the internet. kAlone
// is shared with an isolated guest alone.
class SharedFolders {
public:
  SharedFolders() : kept_(readFile(kApprovals)) {
    // A run stopped before the last one ended may have left its folders.
    std::error_code ignored;
    for (const auto &path : {kShared, kReadOnly, kDeclined, kLater, kAlone}) {
      std::filesystem::remove_all(path, ignored);
    }
    (void)mkdir("/User/State", 0755);
    (void)mkdir("/User/State/Policy", 0700);
    for (const auto &path :
         {kShared, kShared + "/sub", kReadOnly, kDeclined, kDeclined + "/.git", kDeclined + "/sub",
          kLater, kLater + "/.git", kLater + "/src", kAlone}) {
      (void)mkdir(path.c_str(), 0755);
    }
    for (const auto &[path, bytes] : {std::pair{kShared + "/hello.txt", "from the host\n"},
                                      std::pair{kReadOnly + "/kept.txt", "kept\n"},
                                      std::pair{kAlone + "/alone.txt", "for one\n"}}) {
      if (!writeFile(path, bytes)) {
        base::logError("Linux: %s could not be written (%s).", path.c_str(), strerror(errno));
        return;
      }
    }
    shared_ = answer(false);
  }

  ~SharedFolders() {
    if (kept_.empty()) {
      (void)unlink(kApprovals.c_str());
    } else {
      (void)writeFile(kApprovals, kept_);
    }
    std::error_code ignored;
    for (const auto &path : {kShared, kReadOnly, kDeclined, kLater, kAlone}) {
      std::filesystem::remove_all(path, ignored);
    }
  }

  bool shared() const { return shared_; }

  // Writes the answers, with kLater allowed where `later` says, another host for the isolated guest
  // where `host` does, and the host's commands declined the tool and Linux's applications unless
  // `inspect` allows them.
  bool answer(bool later, bool host = false, bool inspect = true) {
    auto folder = [](const std::string &path, bool write) {
      return R"({"folder": ")" + path + R"(", "write": )" + (write ? "true" : "false") + "}";
    };
    const std::string commands = R"({"uses": "vms:inspect"})";
    auto approved = folder(kShared, true) + ", " + folder(kReadOnly, false) +
                    (later ? ", " + folder(kLater, true) : "") +
                    R"(, {"uses": "network:local"}, {"uses": "devices:hid:controllers"})" +
                    (inspect ? ", " + commands : "");
    auto declined = folder(kDeclined, true) + R"(, {"uses": "network:internet"})" +
                    (inspect ? "" : ", " + commands);
    auto kept = R"({"applications": {"/User/Apps/Linux/Linux": {"approved": [)" + approved +
                R"(], "declined": [)" + declined + "]}";
    std::string none = R"({"uses": "network:internet"}, {"uses": "network:local"})";
    for (const auto &name : kIsolated) {
      auto alone = name == kIsolated[0];
      auto hosts = R"(, {"uses": "network:internet/host.test"})" +
                   std::string(host ? R"(, {"uses": "network:internet/later.test"})" : "");
      kept += R"(, "/User/Apps/Linux/Isolated/)" + name + R"(": {"approved": [)" +
              (alone ? folder(kAlone, true) + hosts : "") + R"(], "declined": [)" +
              (alone ? folder(kShared, true) : none) + "]}";
    }
    kept += R"(, ")" + kToolProgram + R"(": {"approved": [)" + folder(kToolFolder, true) +
            R"(, {"uses": "network:internet/host.test"})" + (inspect ? ", " + commands : "") +
            R"(], "declined": [)" + (inspect ? "" : commands) + "]}";
    if (!writeFile(kApprovals, kept + "}}")) {
      base::logError("Linux: %s could not be written (%s).", kApprovals.c_str(), strerror(errno));
      return false;
    }
    return true;
  }

private:
  std::string kept_;
  bool shared_ = false;
};

// Folders shared with Linux are at the same paths in it, above them only the names leading to
// them: Linux reads, writes, renames, links and dates files in the one it may change, which the
// host then sees, and is refused in the one it may only read.
int testLinuxFolders(SharedFolders &folders) {
  int failures = 0;
  failures += expectLinux({"cat", "/Home/LinuxShared/hello.txt"}, 0, "from the host\n", 30);
  failures += expectLinux({"ls", "/User", "/User/Home"}, 0,
                          "/User:\nHome\n\n/User/Home:\nLinuxReadOnly\nLinuxShared\n", 30);

  // A command starts where `linux` runs, in a folder shared or within one, and in its home in a
  // folder refused: one in a git work tree is the tree's root.
  auto *login = getlogin();
  auto home = "/home/" + std::string(login ? login : "user") + "\n";
  failures += expectLinux({"pwd"}, 0, (kShared + "/sub\n").c_str(), 30, "/Home/LinuxShared/sub");
  failures += expectLinux({"pwd"}, 0, home.c_str(), 30, kDeclined + "/sub");
  failures += expectLinux({"sh", "-c", "test -e /User/State || test -e /User/Apps || echo missing"},
                          0, "missing\n", 30);
  failures += expectLinux(
      {"sh", "-c",
       "cd " + kShared +
           " && echo from linux > made.txt && mkdir -p d/e && mv made.txt d/e/moved.txt && "
           "ln -s hello.txt link && readlink link && cat link && touch -d @1700000000 hello.txt && "
           "stat -c %Y hello.txt && rm -r d/e && ls d"},
      0, "hello.txt\nfrom the host\n1700000000\n", 30);
  struct stat status = {};
  if ((stat((kShared + "/hello.txt").c_str(), &status) != 0) || (status.st_mtime != 1700000000) ||
      (access((kShared + "/d").c_str(), F_OK) != 0) ||
      (access((kShared + "/d/e").c_str(), F_OK) == 0)) {
    base::logError("Linux: the host did not see what Linux changed in a shared folder.");
    ++failures;
  }
  failures += expectLinux({"sh", "-c",
                           "cat " + kReadOnly + "/kept.txt; echo x 2>/dev/null > " + kReadOnly +
                               "/new || echo refused"},
                          0, "kept\nrefused\n", 30);

  // More than a request carries each way, copied by Linux and compared by the host.
  std::string pattern(3 << 20, '\0');
  for (size_t index = 0; index < pattern.size(); ++index) {
    pattern[index] = static_cast<char>(index % 251);
  }
  if (!writeFile(kShared + "/pattern", pattern)) {
    base::logError("Linux: the pattern could not be written.");
    return failures + 1;
  }
  failures += expectLinux({"cp", kShared + "/pattern", kShared + "/copied"}, 0, "", 60);
  if (readFile(kShared + "/copied") != pattern) {
    base::logError("Linux: a copy Linux made in a shared folder is not the same as the original.");
    ++failures;
  }

  // A folder allowed while Linux runs is shared with it as a command starts there.
  if (!folders.answer(true)) {
    return failures + 1;
  }
  failures += expectLinux({"sh", "-c", "pwd; ls .."}, 0, (kLater + "/src\nsrc\n").c_str(), 30,
                          kLater + "/src");
  return failures;
}
// How many lines of `text` are `line`.
size_t linesOf(const std::string &text, const std::string &line) {
  size_t count = 0;
  for (size_t at = 0; at < text.size();) {
    auto end = text.find('\n', at);
    if (end == std::string::npos) {
      end = text.size();
    }
    count += text.compare(at, end - at, line) == 0;
    at = end + 1;
  }
  return count;
}

// Waits up to `seconds` for `path` to hold more than `count` lines that are `line`.
bool waitForLines(const std::string &path, const std::string &line, size_t count, int seconds) {
  for (int tries = 0; tries < seconds * 10; ++tries) {
    if (linesOf(readFile(path), line) > count) {
      return true;
    }
    usleep(100'000);
  }
  return false;
}

// What the host changes in a folder Linux holds, Linux hears of as inotify reports a change made in
// Linux: a file added, rewritten to the same length, and removed, and a directory added and
// removed. Linux reads the file as rewritten, sees a name it had found missing once the host adds
// it, and is told of its own change once.
int testLinuxChanges() {
  const auto folder = kShared + "/watched";
  const auto events = kShared + "/events";
  (void)mkdir(folder.c_str(), 0755);
  (void)unlink(events.c_str());
  int status = -1;
  std::string output, errors;
  std::thread watching([&] {
    status = runLinux({"sh", "-c",
                       "cd " + folder + " && inotifyd - .:ncdw > " + events +
                           " & watcher=$!; sleep 1; touch " + folder +
                           "/ready; while [ ! -e stop ]; do sleep 0.1; done; kill $watcher"},
                      output, 120, nullptr, &errors, folder);
  });

  int failures = 0;
  auto step = [&](const char *what, const std::string &line, size_t count = 0) {
    if (!waitForLines(events, line, count, 20)) {
      base::logError("Linux: inotify did not report %s on the host.", what);
      ++failures;
    }
  };
  for (int tries = 0; (tries < 300) && access((folder + "/ready").c_str(), F_OK); ++tries) {
    usleep(100'000);
  }
  if (!writeFile(folder + "/a.txt", "one\n")) {
    base::logError("Linux: a file could not be written for Linux to hear of.");
    ++failures;
  }
  step("a file added", "n\t.\ta.txt");
  usleep(1'000'000);
  failures += expectLinux({"cat", folder + "/a.txt"}, 0, "one\n", 30);
  auto modified = linesOf(readFile(events), "c\t.\ta.txt");
  (void)writeFile(folder + "/a.txt", "two\n");
  step("a file rewritten", "c\t.\ta.txt", modified);
  failures += expectLinux({"cat", folder + "/a.txt"}, 0, "two\n", 30);
  (void)mkdir((folder + "/sub").c_str(), 0755);
  step("a directory added", "n\t.\tsub");
  (void)unlink((folder + "/a.txt").c_str());
  step("a file removed", "d\t.\ta.txt");
  (void)rmdir((folder + "/sub").c_str());
  step("a directory removed", "d\t.\tsub");

  // The loop ends once Linux sees the name it found missing.
  (void)writeFile(folder + "/stop", "");
  watching.join();
  if (status != 0) {
    base::logError("Linux: the command watching a shared folder exited with %d (%s).", status,
                   errors.c_str());
    ++failures;
  }
  auto reported = readFile(events);
  if (linesOf(reported, "n\t.\tready") != 1) {
    base::logError("Linux: inotify reported a file Linux added %zu times, not once:\n%s",
                   linesOf(reported, "n\t.\tready"), reported.c_str());
    ++failures;
  }
  return failures;
}

// Linux maps a file of a megabyte or more on the user volume into its window rather than reading
// copies: reading the file leaves Linux's cache as it was, a copy Linux makes is the same, the host
// sees what Linux writes into the file at once, and Linux reads what the host adds to it.
int testLinuxMapped() {
  const auto path = kShared + "/mapped";
  const auto staged = std::string("/User/Home/LinuxMapped");
  constexpr size_t kFirst = (3 << 20) + 100 * 1024;
  constexpr size_t kAdded = 200 * 1024;
  auto pattern = [](size_t from, size_t size) {
    std::string bytes(size, '\0');
    for (size_t index = 0; index < size; ++index) {
      bytes[index] = static_cast<char>((from + index) % 251);
    }
    return bytes;
  };
  // Made whole beside the folder, so that Linux first sees it at its length.
  if (!writeFile(staged, pattern(0, kFirst)) || (rename(staged.c_str(), path.c_str()) != 0)) {
    base::logError("Linux: a file for Linux to map could not be made.");
    return 1;
  }

  int failures = 0;
  failures += expectLinux(
      {"sh", "-c",
       "before=$(awk '/^Cached:/ {print $2}' /proc/meminfo); cat " + path +
           " > /dev/null; after=$(awk '/^Cached:/ {print $2}' /proc/meminfo); "
           "[ $((after - before)) -lt 1024 ] && echo mapped || echo \"cached $((after - before)) "
           "KB\""},
      0, "mapped\n", 30);
  failures += expectLinux({"cp", path, kShared + "/mapped-copy"}, 0, "", 60);
  if (readFile(kShared + "/mapped-copy") != pattern(0, kFirst)) {
    base::logError("Linux: a copy Linux made of a file it maps is not the same as the original.");
    ++failures;
  }

  failures += expectLinux(
      {"sh", "-c",
       "printf 'from Linux' | dd of=" + path + " bs=1 seek=2097152 conv=notrunc 2>/dev/null"},
      0, "", 30);
  if (readFile(path).compare(2097152, 10, "from Linux") != 0) {
    base::logError("Linux: the host did not see what Linux wrote into a file it maps.");
    ++failures;
  }

  {
    std::ofstream out(path, std::ios::binary | std::ios::app);
    auto added = pattern(kFirst, kAdded);
    out.write(added.data(), static_cast<std::streamsize>(added.size()));
  }
  auto length = std::to_string(kFirst + kAdded);
  failures +=
      expectLinux({"sh", "-c",
                   "i=0; while [ $(stat -c %s " + path + ") -ne " + length +
                       " ] && [ $i -lt 200 ]; do sleep 0.1; i=$((i + 1)); done; tail -c " +
                       std::to_string(kAdded) + " " + path + " > " + kShared + "/mapped-tail"},
                  0, "", 60);
  if (readFile(kShared + "/mapped-tail") != pattern(kFirst, kAdded)) {
    base::logError("Linux: Linux did not read what the host added to a file it maps.");
    ++failures;
  }
  for (const auto *name : {"/mapped", "/mapped-copy", "/mapped-tail"}) {
    (void)unlink((kShared + name).c_str());
  }
  return failures;
}

std::string digestOf(const std::string &bytes);

// Counts what vfs::PathWatch reports of a directory's names, on an executor of its own thread.
class DirectoryFollower {
public:
  explicit DirectoryFollower(const std::string &path) : runner_([this] { executor_.run(); }) {
    executor_.post([this, path] {
      watch_ = std::make_unique<vfs::PathWatch>(
          executor_, path, [this] { ++calls; }, 0, vfs::PathWatch::Scope::kContents);
    });
  }

  ~DirectoryFollower() {
    executor_.post([this] {
      watch_.reset();
      executor_.stop();
    });
    runner_.join();
  }

  // Waits up to `seconds` for the count to pass `seen`. Whether it did.
  bool passes(unsigned seen, int seconds) const {
    for (int waited = 0; (calls <= seen) && (waited < seconds * 100); ++waited) {
      usleep(10'000);
    }
    return calls > seen;
  }

  std::atomic<unsigned> calls{0};

private:
  base::Executor executor_;
  std::unique_ptr<vfs::PathWatch> watch_;
  std::thread runner_;
};

// Writes a file and syncs it, which hands it to Linux at once rather than as it is written back.
bool writeSynced(const std::string &path, const std::string &bytes) {
  auto descriptor = open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
  if (descriptor < 0) {
    return false;
  }
  auto written = write(descriptor, bytes.data(), bytes.size());
  auto synced = fsync(descriptor) == 0;
  return (close(descriptor) == 0) && synced && (written == static_cast<ssize_t>(bytes.size()));
}

// The names in a directory, sorted, a line each.
std::string namesIn(const std::string &path) {
  std::vector<std::string> names;
  if (auto *directory = opendir(path.c_str())) {
    while (auto *entry = readdir(directory)) {
      std::string name = entry->d_name;
      if ((name != ".") && (name != "..")) {
        names.push_back(name);
      }
    }
    closedir(directory);
  }
  std::sort(names.begin(), names.end());
  std::string listed;
  for (const auto &name : names) {
    listed += name + "\n";
  }
  return listed;
}

// Linux's home directory is a volume of the host's once a guest has run: the host reads what Linux
// made there, a link and a file of many reads included, and Linux reads what the host makes,
// renames and removes there, as its user. A directory the host watches tells it of a file Linux
// adds.
int testLinuxHome() {
  // The namespace names it for its label, which no other volume of the run has.
  const std::string volume = "/Volumes/Linux";
  for (int tries = 0; (tries < 100) && access(volume.c_str(), F_OK); ++tries) {
    usleep(100'000);
  }
  if (access(volume.c_str(), F_OK)) {
    base::logError("Linux: its files are not at %s.", volume.c_str());
    return 1;
  }
  const auto folder = volume + "/hosted";
  int failures = 0;
  std::string digest;
  auto status = runLinux({"sh", "-c",
                          "rm -rf ~/hosted && mkdir -p ~/hosted/sub && printf 'made in Linux\\n' > "
                          "~/hosted/a.txt && ln -s a.txt ~/hosted/link && head -c 300000 "
                          "/dev/urandom > ~/hosted/large && sha256sum ~/hosted/large"},
                         digest, 30);
  // A command run in it starts there.
  failures += expectLinux({"sh", "-c", "[ \"$PWD\" = ~/hosted/sub ]"}, 0, "", 30, folder + "/sub");
  digest = "sha256:" + digest.substr(0, digest.find(' '));
  if (status != 0) {
    base::logError("Linux: files for the host to read could not be made (%d).", status);
    return 1;
  }
  if (readFile(folder + "/a.txt") != "made in Linux\n") {
    base::logError("Linux: the host read \"%s\" from a file Linux made.",
                   readFile(folder + "/a.txt").c_str());
    ++failures;
  }
  char target[64] = {};
  auto length = readlink((folder + "/link").c_str(), target, sizeof(target) - 1);
  if ((length != 5) || strcmp(target, "a.txt")) {
    base::logError("Linux: the host read a link Linux made as \"%s\" (%zd).", target, length);
    ++failures;
  }
  if (digestOf(readFile(folder + "/large")) != digest) {
    base::logError("Linux: the host read a different large file than Linux made.");
    ++failures;
  }
  struct stat found = {};
  if ((stat((folder + "/sub").c_str(), &found) != 0) || !S_ISDIR(found.st_mode) ||
      (namesIn(folder) != "a.txt\nlarge\nlink\nsub\n")) {
    base::logError("Linux: the host listed \"%s\" where Linux made a.txt, large, link and sub.",
                   namesIn(folder).c_str());
    ++failures;
  }

  // What the host makes is the user's in Linux.
  std::string large(200 * 1024 + 17, '\0');
  for (size_t index = 0; index < large.size(); ++index) {
    large[index] = static_cast<char>(index % 253);
  }
  if (!writeSynced(folder + "/b.txt", "made on the host\n") ||
      !writeSynced(folder + "/written", large)) {
    base::logError("Linux: the host could not write in Linux's home directory.");
    ++failures;
  }
  failures += expectLinux({"sh", "-c", "cat ~/hosted/b.txt"}, 0, "made on the host\n", 30);
  std::string written;
  status = runLinux({"sh", "-c", "stat -c %u ~/hosted/b.txt && sha256sum ~/hosted/written"},
                    written, 30);
  auto newline = written.find('\n');
  if ((status != 0) || (newline == std::string::npos) || (written.substr(0, newline) != "1000") ||
      ("sha256:" + written.substr(newline + 1, written.find(' ', newline) - newline - 1) !=
       digestOf(large))) {
    base::logError("Linux: what the host wrote reads in Linux as \"%s\" (%d).", written.c_str(),
                   status);
    ++failures;
  }

  if ((rename((folder + "/b.txt").c_str(), (folder + "/c.txt").c_str()) != 0) ||
      (unlink((folder + "/written").c_str()) != 0) || (rmdir((folder + "/sub").c_str()) != 0)) {
    base::logError("Linux: the host could not rename and remove in Linux's home directory: %s.",
                   strerror(errno));
    ++failures;
  }
  failures += expectLinux({"sh", "-c", "ls ~/hosted"}, 0, "a.txt\nc.txt\nlarge\nlink\n", 30);

  {
    DirectoryFollower follower(folder);
    if (!follower.passes(0, 10)) {
      base::logError("Linux: the host could not watch a directory in Linux's home directory.");
      ++failures;
    }
    auto seen = follower.calls.load();
    failures += expectLinux({"sh", "-c", "touch ~/hosted/d.txt"}, 0, "", 30);
    if (!follower.passes(seen, 10)) {
      base::logError("Linux: the host was not told of a file Linux added where it watches.");
      ++failures;
    }
  }
  failures += expectLinux({"sh", "-c", "rm -r ~/hosted"}, 0, "", 30);
  return failures;
}

// Linux reaches the local network through the host, and not the internet, which it was refused:
// the run's HTTP server and DNS server, at QEMU's host, over TCP and UDP. Names it looks up are the
// host's, which may not ask DNS servers without the internet, but knows localhost. Only with a
// network attached, which is when tools/run.py names the servers.
int testLinuxNetwork() {
  auto http = base::commandLineOption("nethttp");
  auto dns = base::commandLineOption("netdns");
  if (!http || http->empty() || !dns || dns->empty()) {
    base::logInfo("Linux: the network is not checked. The run attached none.");
    return 0;
  }
  auto server = "http://10.0.2.2:" + *http;
  int failures = 0;
  failures +=
      expectLinux({"wget", "-q", "-O", "-", server + "/hello"}, 0, "hello from the fixture\n", 30);
  failures += expectLinux({"sh", "-c",
                           "wget -q -O /tmp/bytes " + server +
                               "/bytes/4194304 && stat -c %s /tmp/bytes && rm /tmp/bytes"},
                          0, "4194304\n", 60);
  // BusyBox's wget posts a file as text, up to its first zero byte.
  failures += expectLinux({"sh", "-c",
                           "seq 400000 > /tmp/sent && wget -q -O - --post-file /tmp/sent " +
                               server + "/echo | cmp - /tmp/sent && echo same; rm /tmp/sent"},
                          0, "same\n", 60);
  failures += expectLinux(
      {"sh", "-c", "nslookup -type=a -port=" + *dns + " host.test 10.0.2.2 | grep -o 192.0.2.10"},
      0, "192.0.2.10\n", 30);
  failures += expectLinux({"sh", "-c", "nslookup -type=a localhost | grep -o 127.0.0.1"}, 0,
                          "127.0.0.1\n", 30);
  failures +=
      expectLinux({"sh", "-c", "nslookup -type=a host.test | grep -o REFUSED"}, 0, "REFUSED\n", 30);
  // A program's connect fails as the host's does, rather than succeeding before the host has tried:
  // at a port nothing listens on, and at an address Linux may not reach.
  failures += expectLinux({"sh", "-c",
                           "wget -q -T 10 -O /dev/null http://10.0.2.2:1/ 2>&1 | "
                           "grep -o 'connect to remote host.*'"},
                          0, "connect to remote host (10.0.2.2): Connection refused\n", 30);
  failures += expectLinux({"sh", "-c",
                           "wget -q -T 10 -O /dev/null http://192.0.2.1/ 2>&1 | "
                           "grep -o 'connect to remote host.*'"},
                          0, "connect to remote host (192.0.2.1): Host is unreachable\n", 30);
  // Linux has an interface of its own, whose address its programs reach each other at.
  failures += expectLinux({"sh", "-c",
                           "ip -o -4 address show dev eth0 | grep -o 'inet [0-9.]*'; "
                           "echo own | nc -l -p 8125 & for try in $(seq 50); do "
                           "nc 192.0.0.2 8125 </dev/null 2>/dev/null && break; sleep 0.1; done"},
                          0, "inet 192.0.0.2\nown\n", 30);
  return failures;
}

// Linux's time zone is this computer's, as it changes.
int testLinuxZone() {
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.time", error);
  if (!store || !store->set("zone", settings::Value("Asia/Tokyo"), error) || !store->save(error)) {
    base::logError("Linux: the time zone could not be set.");
    return 1;
  }
  auto failures = expectLinux({"sh", "-c",
                               "for try in $(seq 50); do test $(date +%Z) = JST && break; "
                               "sleep 0.1; done; date -d @0 '+%H:%M %z %Z'"},
                              0, "09:00 +0900 JST\n", 30);
  if (!store->reset("zone", error) || !store->save(error)) {
    base::logError("Linux: the time zone could not be reset.");
    ++failures;
  }
  return failures;
}

// The lines `seq` prints counting to `last`.
std::string counted(int last) {
  std::string lines;
  for (int number = 1; number <= last; ++number) {
    lines += std::to_string(number) + "\n";
  }
  return lines;
}

// Whether AccessProbe, restricted to `uses` in a sandbox of its own, connects to `port` on
// loopback.
bool probeConnects(const char *uses, uint16_t port) {
  auto text = std::to_string(port);
  const char *arguments[] = {"/Desktop/Apps/AccessProbe",
                             "launch",
                             "--uses",
                             uses,
                             "--temporary",
                             "linux",
                             "connect",
                             "127.0.0.1",
                             text.c_str(),
                             nullptr};
  char *environment[] = {nullptr};
  pid_t pid = 0;
  int status = 0;
  return !posix_spawn(&pid, arguments[0], nullptr, nullptr, const_cast<char **>(arguments),
                      environment) &&
         (waitpid(pid, &status, 0) == pid) && WIFEXITED(status) && (WEXITSTATUS(status) == 0);
}

// A connection to `port` on loopback, tried until a listener takes it, or -1.
int connectWhenListening(uint16_t port, int seconds) {
  for (int tries = 0; tries < seconds * 4; ++tries) {
    int socket = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if ((socket >= 0) &&
        !connect(socket, reinterpret_cast<sockaddr *>(&address), sizeof(address))) {
      return socket;
    }
    if (socket >= 0) {
      close(socket);
    }
    usleep(250'000);
  }
  return -1;
}

// Sends `sending` on `socket` and takes what comes back until the other end has ended, then ends
// this end. False if that takes longer than `seconds`.
bool exchange(int socket, const std::string &sending, std::string &received, int seconds) {
  (void)fcntl(socket, F_SETFL, O_NONBLOCK);
  size_t sent = 0;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  for (bool ended = false; !ended || (sent < sending.size());) {
    if (std::chrono::steady_clock::now() > deadline) {
      return false;
    }
    pollfd waiting = {
        socket, static_cast<short>((ended ? 0 : POLLIN) | ((sent < sending.size()) ? POLLOUT : 0)),
        0};
    if (poll(&waiting, 1, 100) <= 0) {
      continue;
    }
    if (waiting.revents & (POLLIN | POLLHUP | POLLERR)) {
      char buffer[16 << 10];
      auto count = recv(socket, buffer, sizeof(buffer), 0);
      if (count > 0) {
        received.append(buffer, static_cast<size_t>(count));
      } else if ((count == 0) || ((errno != EAGAIN) && (errno != EWOULDBLOCK))) {
        ended = true;
      }
    }
    if ((waiting.revents & POLLOUT) && (sent < sending.size())) {
      auto count = send(socket, sending.data() + sent, sending.size() - sent, MSG_NOSIGNAL);
      if (count > 0) {
        sent += static_cast<size_t>(count);
      } else if ((errno != EAGAIN) && (errno != EWOULDBLOCK)) {
        return false;
      }
    }
  }
  return !shutdown(socket, SHUT_WR);
}

// A server in Linux is reached on this computer's loopback at the port it listens on, both ways
// and with each end ending its sending in turn, and from another sandbox by a program with
// network:local. nc serves once, ends its sending when its input ends and stops when the
// connection's other end ends; a program in another sandbox without network:local is refused, as
// useNetworkReach checks.
int testLinuxServers() {
  constexpr uint16_t kProbed = 8124;
  constexpr uint16_t kServed = 8123;
  std::string output, errors;
  int status = -1;
  std::thread server([&] {
    status = runLinux({"sh", "-c",
                       "nc -l -p " + std::to_string(kProbed) +
                           " </dev/null >/dev/null; seq 20000 | "
                           "nc -l -p " +
                           std::to_string(kServed) +
                           " >/tmp/received; seq 30000 | "
                           "cmp - /tmp/received && echo same; rm -f /tmp/received"},
                      output, 90, nullptr, &errors);
  });
  int failures = 0;
  auto probed = false;
  for (int tries = 0; !probed && (tries < 60); ++tries) {
    probed = probeConnects("network:local", kProbed);
    if (!probed) {
      usleep(250'000);
    }
  }
  if (!probed) {
    base::logError("Linux: a program in another sandbox with network:local could not connect to "
                   "a server in Linux.");
    ++failures;
  }
  auto socket = connectWhenListening(kServed, 30);
  std::string received;
  if ((socket < 0) || !exchange(socket, counted(30000), received, 30) ||
      (received != counted(20000))) {
    base::logError("Linux: a connection to a server in Linux %s, and took %zu bytes.",
                   (socket < 0) ? "could not be made" : "failed", received.size());
    ++failures;
  }
  if (socket >= 0) {
    close(socket);
  }
  server.join();
  if ((status != 0) || (output != "same\n")) {
    base::logError("Linux: the server in Linux exited with %d and printed \"%s%s\", expecting 0 "
                   "and \"same\".",
                   status, output.c_str(), errors.c_str());
    ++failures;
  }
  return failures;
}
// A blob's digest, as registries name it.
std::string digestOf(const std::string &bytes) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned length = 0;
  if (EVP_Digest(bytes.data(), bytes.size(), digest, &length, EVP_sha256(), nullptr) != 1) {
    return {};
  }
  std::string text = "sha256:";
  for (unsigned index = 0; index < length; ++index) {
    char pair[3];
    snprintf(pair, sizeof(pair), "%02x", digest[index]);
    text += pair;
  }
  return text;
}

// Puts `bytes`, of `type`, at `path` on the run's HTTP server, which then serves them there as a
// registry of images would (FixtureHandler in tools/run.py), and says whether it took them.
bool putInRegistry(const std::string &path, const std::string &type, const std::string &bytes) {
  auto port = base::commandLineOption("nethttp");
  auto connection = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_in address = {};
  address.sin_family = AF_INET;
  address.sin_port = htons(static_cast<uint16_t>(port ? atoi(port->c_str()) : 0));
  auto sent = (connection >= 0) && (inet_pton(AF_INET, "10.0.2.2", &address.sin_addr) == 1) &&
              (connect(connection, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0);
  auto request = "PUT " + path + " HTTP/1.1\r\nHost: 10.0.2.2\r\nContent-Type: " + type +
                 "\r\nContent-Length: " + std::to_string(bytes.size()) +
                 "\r\nConnection: close\r\n\r\n" + bytes;
  for (size_t at = 0; sent && (at < request.size());) {
    auto count = send(connection, request.data() + at, request.size() - at, MSG_NOSIGNAL);
    sent = count > 0;
    at += static_cast<size_t>(std::max<ssize_t>(count, 0));
  }
  std::string answer;
  char buffer[256];
  for (ssize_t count; sent && ((count = recv(connection, buffer, sizeof(buffer), 0)) > 0);) {
    answer.append(buffer, static_cast<size_t>(count));
  }
  if (connection >= 0) {
    close(connection);
  }
  return answer.starts_with("HTTP/1.1 201");
}

// Environments: Debian 13, the default, is not downloaded without a terminal to ask on unless told
// to, nor without the internet. Where a network is attached, an image of two layers, made from
// Linux's own userland and a second that removes a file and adds one, is pulled from the run's HTTP
// server, and commands run in it as the user, with what its configuration names and the shared
// folders, may make namespaces of their own, as browsers' sandboxes do, and run programs as root
// with pkexec where the environment has sudo, which it may not get. They have the desktop's fonts
// to read and a fontconfig file that finds them. One whose layer does not match its digest is not
// installed. `image` is then the first's name, which isolated guests use. The image's userland, for
// a layer: what a command in `system` sees but the agent and Docker's engine, as tar's arguments.
constexpr char kUserland[] =
    "--exclude=usr/lib/desktop --exclude=etc/shadow --exclude=usr/bin/dockerd "
    "--exclude=usr/bin/docker-proxy --exclude=usr/bin/docker-init --exclude=usr/bin/containerd "
    "--exclude=usr/bin/containerd-shim-runc-v2 --exclude=usr/bin/runc bin etc lib sbin usr";

int testLinuxEnvironments(std::string &image) {
  int failures = 0;
  auto expectRefused = [&](std::vector<std::string> arguments, const char *saying, int seconds) {
    std::string output, errors;
    auto status = runLinux(arguments, output, seconds, nullptr, &errors);
    if ((status != 1) || (errors.find(saying) == std::string::npos)) {
      base::logError("Linux: linux %s exited with %d and printed \"%s%s\", expecting 1 and \"%s\".",
                     arguments.back().c_str(), status, output.c_str(), errors.c_str(), saying);
      ++failures;
    }
  };
  expectRefused({"--", "true"}, "Debian 13 is not installed. Download it with linux --install.",
                30);
  expectRefused({"--install", "true"},
                "Could not download Debian 13: Linux may not use the internet.", 60);

  auto http = base::commandLineOption("nethttp");
  if (!http || http->empty()) {
    base::logInfo("Linux: images are not pulled. The run attached no network.");
    return failures;
  }
  std::string first, second, errors;
  auto status = runLinux(
      {"sh", "-c", std::string("tar -czf - -C / ") + kUserland + " 2>/dev/null; test -e /etc/motd"},
      first, 120, nullptr, &errors);
  status = status
               ? status
               : runLinux({"sh", "-c",
                           "mkdir /tmp/layer && cd /tmp/layer && mkdir etc && touch etc/.wh.motd "
                           "&& echo second > etc/layer && tar -czf - etc/.wh.motd etc/layer; "
                           "rm -r /tmp/layer"},
                          second, 30, nullptr, &errors);
  if (status || (first.size() < (1 << 20)) || second.empty()) {
    base::logError("Linux: the layers could not be made: %d, %zu and %zu bytes, \"%s\".", status,
                   first.size(), second.size(), errors.c_str());
    return failures + 1;
  }

  auto put = true;
  auto blob = [&](const std::string &digest, const std::string &bytes) {
    put = putInRegistry("/v2/test/blobs/" + digest, "application/octet-stream", bytes) && put;
  };
  auto described = [](const char *type, const std::string &digest, size_t size) {
    return std::string("{\"mediaType\":\"") + type + "\",\"digest\":\"" + digest +
           "\",\"size\":" + std::to_string(size) + "}";
  };
  constexpr auto kLayer = "application/vnd.oci.image.layer.v1.tar+gzip";
  constexpr auto kManifest = "application/vnd.oci.image.manifest.v1+json";
  std::string configuration = R"({"os":"linux","config":{"Env":["DESKTOP_IMAGE=test"]}})";
  blob(digestOf(configuration), configuration);
  blob(digestOf(first), first);
  blob(digestOf(second), second);
  auto manifest = [&](const std::string &layers) {
    return std::string("{\"schemaVersion\":2,\"mediaType\":\"") + kManifest + "\",\"config\":" +
           described("application/vnd.oci.image.config.v1+json", digestOf(configuration),
                     configuration.size()) +
           ",\"layers\":[" + layers + "]}";
  };
  put = putInRegistry("/v2/test/manifests/1", kManifest,
                      manifest(described(kLayer, digestOf(first), first.size()) + "," +
                               described(kLayer, digestOf(second), second.size()))) &&
        put;
  // A layer served under a digest that is not its own.
  auto wrong = digestOf("not the layer");
  blob(wrong, second);
  put = putInRegistry("/v2/test/manifests/wrong", kManifest,
                      manifest(described(kLayer, wrong, second.size()))) &&
        put;
  if (!put) {
    base::logError("Linux: the run's HTTP server did not take an image.");
    return failures + 1;
  }

  auto registry = "http://10.0.2.2:" + *http + "/test";
  image = registry + ":1";
  std::string output;
  errors.clear();
  status = runLinux({"--environment", image, "--install"}, output, 120, nullptr, &errors);
  if ((status != 0) || (errors.find("Downloading " + image) == std::string::npos)) {
    base::logError("Linux: linux --environment %s --install exited with %d and printed \"%s%s\".",
                   image.c_str(), status, output.c_str(), errors.c_str());
    return failures + 1;
  }
  auto *login = getlogin();
  std::string name = login ? login : "user";
  output.clear();
  errors.clear();
  status = runLinux({"--environment", image, "sh", "-c",
                     "id -un; id -u; echo $DESKTOP_IMAGE; hostname; test -e /usr/lib/desktop || "
                     "echo inside; test -e /etc/motd || echo removed; cat /dev/fd/0 "
                     "/Home/LinuxShared/hello.txt </etc/layer; unshare -U -r id -u; "
                     "if [ -e /usr/bin/sudo ]; then pkexec id -u; "
                     "else pkexec id -u 2>&1 | grep -q 'has no sudo' && echo 0; fi; "
                     "test -r /Desktop/Fonts/Families.txt && grep -q '<dir>/Desktop/Fonts</dir>' "
                     "/etc/fonts/conf.d/52-desktop.conf && echo fonts"},
                    output, 60, nullptr, &errors);
  auto expected =
      name + "\n1000\ntest\nlinux\ninside\nremoved\nsecond\nfrom the host\n0\n0\nfonts\n";
  if ((status != 0) || (output != expected)) {
    base::logError("Linux: a command in the pulled image exited with %d and printed \"%s%s\", "
                   "expecting 0 and \"%s\".",
                   status, output.c_str(), errors.c_str(), expected.c_str());
    ++failures;
  }
  expectRefused({"--environment", registry + ":wrong", "--install"},
                ": a download does not match its digest.", 60);
  return failures;
}

// The sandbox profile the suite's commands from Linux run under, which gives more than any guest
// was given, and its settings for as long as this lives.
constexpr char kDesktopProfile[] = "Suite Linux";

class DesktopProfile {
public:
  DesktopProfile()
      : madeSettings_(!mkdir("/User/Settings", 0700)),
        madeSystem_(!mkdir("/User/Settings/System", 0700)) {
    written_ = writeFile(kPath, std::string("{\"profiles\": {\"") + kDesktopProfile +
                                    "\": {\"uses\": [\"stats\", \"network:local\", "
                                    "\"network:internet\"], \"files\": {\"/Desktop\": \"read\", "
                                    "\"/User/Home\": \"write\"}}}}");
  }

  ~DesktopProfile() {
    (void)unlink(kPath);
    if (madeSystem_) {
      (void)rmdir("/User/Settings/System");
    }
    if (madeSettings_) {
      (void)rmdir("/User/Settings");
    }
  }

  bool written() const { return written_; }

private:
  static constexpr char kPath[] = "/User/Settings/System/Sandbox.json";

  bool madeSettings_;
  bool madeSystem_;
  bool written_ = false;
};

// The host's commands, which programs in Linux run with `desktop` where `linux` was given a profile
// for them: as they are written, in the folder they are run in where it is shared, with their
// input, output, terminal and exit status, with what of the profile their guest was given too, and
// only while what ran them runs. AccessProbe exits with 13 for what is refused and 2 for what is
// missing.
int testLinuxDesktop() {
  DesktopProfile profile;
  if (!profile.written()) {
    base::logError("Linux: the profile for its commands could not be written: %s.",
                   strerror(errno));
    return 1;
  }
  int failures = 0;
  auto expect = [&](const std::string &allowed, const std::string &script, int expected,
                    const std::string &printed, const char *complaint = "",
                    const winsize *terminal = nullptr) {
    std::vector<std::string> arguments = {"--environment", "system", "sh", "-c", script};
    if (!allowed.empty()) {
      arguments.insert(arguments.begin(), {"--desktop", allowed});
    }
    std::string output, errors;
    auto status =
        runLinux(arguments, output, 60, terminal, terminal ? nullptr : &errors, kShared + "/sub");
    if ((status != expected) || (output != printed) ||
        (errors.find(complaint) == std::string::npos)) {
      base::logError("Linux: linux --desktop \"%s\" sh -c '%s' exited with %d and printed \"%s\" "
                     "and \"%s\", expecting %d, \"%s\" and \"%s\".",
                     allowed.c_str(), script.c_str(), status, output.c_str(), errors.c_str(),
                     expected, printed.c_str(), complaint);
      ++failures;
    }
  };

  // Nothing without a profile, or with one that is none.
  expect("", "desktop AccessProbe service stats", 127, "", "nothing is allowed");
  expect("Nonexistent", "true", 1, "", "Nonexistent");
  expect("Full access", "true", 1, "", "limits nothing");

  // The profiles that come with the system: one to see how the computer is, and one that reads the
  // log too. Neither changes a setting.
  expect("Inspect",
         "desktop | grep -c 'Allowed under Inspect'; "
         "desktop AccessProbe service stats; echo $?; "
         "desktop AccessProbe service volumes; echo $?; "
         "desktop AccessProbe reach 10.0.2.2 80 && echo reached; "
         "desktop AccessProbe lists " +
             kShared +
             " sub; echo $?; "
             "desktop Settings describe system.mouse.naturalScrolling | grep -c 'Type: boolean'; "
             "desktop Settings set system.mouse.naturalScrolling true 2>/dev/null; "
             "test $? = 0 && echo changed; "
             "desktop Settings propose system.sandbox.profiles={} 2>/dev/null; echo $?; "
             "desktop logview >/dev/null 2>&1; test $? = 0 && echo read; "
             "desktop missing-command 2>/dev/null",
         127, "1\n0\n13\n2\n1\n2\n");
  expect("Diagnose", "desktop logview | grep -c . >/dev/null && echo read", 0, "read\n");
  // A command that ends with input still to come gives its status all the same.
  expect("Inspect",
         "for i in $(seq 20); do seq 100000 | desktop missing-command 2>/dev/null; echo $?; done | "
         "uniq",
         0, "127\n");

  // Its words, its input and its output, each more than is carried at once, its folder and its
  // status. What sudo starts, without the variable that names the command, has what the last that
  // allowed something did.
  expect(kDesktopProfile,
         "desktop AccessProbe write '$HOME  is \"it\"'; ls; rm '$HOME  is \"it\"'; "
         "seq 200000 | desktop AccessProbe copy | md5sum | cut -d ' ' -f 1 >/tmp/copied; "
         "seq 200000 | md5sum | cut -d ' ' -f 1 | cmp - /tmp/copied && echo same; rm /tmp/copied; "
         "env -u DESKTOP_COMMAND desktop AccessProbe service stats; echo $?; "
         "DESKTOP_COMMAND=0 desktop AccessProbe service stats 2>/dev/null; echo $?; "
         "desktop AccessProbe service devices",
         13, "$HOME  is \"it\"\nsame\n0\n127\n");
  // On a terminal, one of the same size.
  winsize size = {};
  size.ws_row = 34;
  size.ws_col = 102;
  expect(kDesktopProfile, "desktop AccessProbe terminal", 0, "34 102\r\n", "", &size);

  // The folders shared with this guest, as they are shared with it, and the network it reaches.
  auto write = [](const std::string &path) {
    return "desktop AccessProbe write " + path + "; echo $?; ";
  };
  auto folders = write(kShared + "/written") + write(kReadOnly + "/written") +
                 write("/User/Home/written") + "rm " + kShared + "/written; ";
  auto written = std::string("0\n13\n13\n");
  auto network = std::string("true");
  if (auto http = base::commandLineOption("nethttp"); http && !http->empty()) {
    network = "desktop AccessProbe reach 10.0.2.2 " + *http +
              "; echo $?; desktop AccessProbe reach 192.0.2.1 80; echo $?";
    written += "0\n13\n";
  }
  expect(kDesktopProfile, folders + network, 0, written);

  // The programs of Linux's applications, which the variable marks, have Inspect as the person
  // allowed. Nothing else is given their commands.
  expect("",
         kAsApplication + "AccessProbe service stats; echo $?; " + kAsApplication +
             "AccessProbe service volumes; echo $?; " + kAsApplication +
             "logview >/dev/null 2>&1 && echo read; desktop AccessProbe service stats 2>/dev/null",
         127, "0\n13\n");
  std::string output, errors;
  auto status = runLinux({"--serve", applications::kLinux}, output, 30, nullptr, &errors);
  if ((status != 1) || (errors.find("waits for a command") == std::string::npos)) {
    base::logError("Linux: linux --serve that nothing asked for exited with %d and printed \"%s\".",
                   status, errors.c_str());
    ++failures;
  }

  // A command ends with what ran it, and with `linux`.
  auto runs = [] { return processNamed("AccessProbe").has_value(); };
  expect(kDesktopProfile,
         "desktop AccessProbe answer /tmp/answering & sleep 1; kill $!; wait $! 2>/dev/null; true",
         0, "");
  for (int tries = 0; (tries < 50) && runs(); ++tries) {
    usleep(100'000);
  }
  if (runs()) {
    base::logError("Linux: a host's command still ran 5 s after its desktop ended.");
    ++failures;
  }
  failures += expectTerminated({"--desktop", kDesktopProfile, "--environment", "system", "desktop",
                                "AccessProbe", "answer", "/tmp/answered"},
                               "a host's command", runs);
  return failures;
}

// An isolated guest has its own files, the folder allowed it and not those Linux has, and of the
// network the host it was given. Given another host while nothing runs in it, it starts again with
// what it had in memory. Others are made from one installing of `image`, which is empty where the
// run attached no network. Each is deleted with what it kept.
int testLinuxIsolated(SharedFolders &folders, const std::string &image) {
  const auto &alone = kIsolated[0];
  int failures = 0;
  auto expect = [&](std::vector<std::string> arguments, int expected, const std::string &printed,
                    const char *complaint, const std::string &directory = "/") {
    std::string output, errors;
    auto status = runLinux(arguments, output, 180, nullptr, &errors, directory);
    if ((status != expected) || (output != printed) ||
        (errors.find(complaint) == std::string::npos)) {
      std::string command;
      for (const auto &argument : arguments) {
        command += " " + argument;
      }
      base::logError("Linux: linux%s exited with %d and printed \"%s%s\", expecting %d, \"%s\" and "
                     "\"%s\".",
                     command.c_str(), status, output.c_str(), errors.c_str(), expected,
                     printed.c_str(), complaint);
      ++failures;
    }
    return errors;
  };
  // One a run stopped before its end left.
  for (const auto &name : kIsolated) {
    std::string output, errors;
    (void)runLinux({"--remove", name}, output, 60, nullptr, &errors);
  }

  expect({"--isolated", alone, "--environment", "system", "sh", "-c",
          "pwd; cat alone.txt; ls /User/Home; echo back > back.txt; echo mine > ~/mine; "
          "echo kept > /tmp/kept; test -e /run/desktop/host/User/State || echo none"},
         0, kAlone + "\nfor one\nLinuxAlone\nnone\n", "", kAlone);
  if (readFile(kAlone + "/back.txt") != "back\n") {
    base::logError("Linux: the host did not see what an isolated guest wrote.");
    ++failures;
  }
  expect({"sh", "-c", "test -e ~/mine || echo apart"}, 0, "apart\n", "");
  // The host's commands see its folders and reach its hosts, and not the others Linux has.
  {
    DesktopProfile profile;
    std::string script = "desktop AccessProbe write " + kAlone +
                         "/written; echo $?; rm written; desktop AccessProbe lists " + kShared +
                         " sub; echo $?";
    std::string printed = "0\n2\n";
    if (auto http = base::commandLineOption("nethttp"); http && !http->empty()) {
      script += "; desktop AccessProbe reach 10.0.2.2 " + *http +
                "; echo $?; desktop AccessProbe lookup later.test; echo $?; "
                "desktop AccessProbe lookup host.test; test $? = 13 || echo asked";
      printed += "13\n13\nasked\n";
    }
    expect({"--isolated", alone, "--desktop", kDesktopProfile, "--environment", "system", "sh",
            "-c", script},
           0, printed, "", kAlone);
  }
  // What is installed in its home is run by name.
  expect({"--isolated", alone, "sh", "-c",
          "mkdir -p ~/.local/bin && printf '#!/bin/sh\necho own\n' > ~/.local/bin/ours && "
          "chmod 755 ~/.local/bin/ours"},
         0, "", "");
  expect({"--isolated", alone, "ours"}, 0, "own\n", "");
  expect({"--isolated", alone, "--environment", "system", "pwd"}, 0,
         "/home/" + std::string(getlogin() ? getlogin() : "user") + "\n", "", kShared);
  expect({"--isolated", alone, "--environment", "debian:13", "true"}, 1, "",
         "was made with system");
  expect({"--list"}, 0, alone + "  system  running\n", "");
  if (auto http = base::commandLineOption("nethttp"); http && !http->empty()) {
    // The local network is not the internet, and only the host it was given may be looked up.
    expect({"--isolated", alone, "sh", "-c",
            "wget -q -T 10 -O /dev/null http://10.0.2.2:" + *http +
                "/hello 2>&1 | grep -o 'Host is unreachable'; "
                "nslookup -type=a later.test | grep -o REFUSED; "
                "nslookup -type=a host.test | grep -o REFUSED || echo asked"},
           0, "Host is unreachable\nREFUSED\nasked\n", "");
    (void)folders.answer(true, true);
    expect({"--isolated", alone, "--host", "later.test", "sh", "-c",
            "nslookup -type=a later.test | grep -o REFUSED || cat /tmp/kept ~/mine"},
           0, "kept\nmine\n", "");
  }

  if (!image.empty()) {
    expect({"--isolated", kIsolated[1], "--environment", image, "true"}, 1, "",
           "is not installed. Download it with linux --install --isolated suite-second.");
    auto said = expect(
        {"--isolated", kIsolated[1], "--environment", image, "--install", "cat", "/etc/layer"}, 0,
        "second\n", "Downloading ");
    auto again = expect({"--isolated", kIsolated[2], "--environment", image, "cat", "/etc/layer"},
                        0, "second\n", "");
    if (again.find("Downloading") != std::string::npos) {
      base::logError("Linux: a second isolated guest downloaded its environment again.");
      ++failures;
    }
    expect({"--isolated", kIsolated[2], "sh", "-c", "echo $DESKTOP_IMAGE"}, 0, "test\n", "");
  }

  for (const auto &name : kIsolated) {
    auto made = (name == alone) || !image.empty();
    expect({"--remove", name}, made ? 0 : 1, "", made ? "" : "There is no isolated guest named");
    if (access((kIsolatedState + "/" + name).c_str(), F_OK) == 0) {
      base::logError("Linux: %s is still there once deleted.", name.c_str());
      ++failures;
    }
  }
  if (readFile(kApprovals).find(alone) != std::string::npos) {
    base::logError("Linux: what was allowed an isolated guest is still kept once it is deleted.");
    ++failures;
  }
  return failures;
}

// Installs the suite's Linux tool, whose command runs in `image`. It says where it runs, what is
// there, what it was given, what it reaches and whether it runs one of the host's commands.
bool installLinuxTool(const std::string &image) {
  auto manifest =
      R"({"program": "SuiteTool", "uses": ["network:internet/host.test"],
          "files": {")" +
      kToolFolder + R"(": "write"},
          "linux": {"image": ")" +
      image + R"(", "desktop": "Inspect",
                    "command": ["sh", "-c", "pwd; cat )" +
      kAlone + R"(/alone.txt; echo \"$@\"; )" + R"(echo \"$@\" > )" + kAlone +
      R"(/tool.txt; ls /User/Home; test -e ~/mine || echo apart; )" +
      R"(nslookup -type=a later.test | grep -o REFUSED; )" +
      R"(desktop AccessProbe service stats; echo $?", "tool"]}})";
  auto program = std::string("#!/Desktop/Tools/linux --tool\n");
  (void)mkdir("/User/Apps", 0755);
  return ((mkdir(kTool.c_str(), 0755) == 0) || (errno == EEXIST)) &&
         writeFile(kTool + "/Manifest.json", manifest) && writeFile(kToolProgram, program) &&
         (chmod(kToolProgram.c_str(), 0755) == 0);
}

// Runs a command line through the Open service, as the launcher does, and returns its exit code, or
// a negated status.
int openCommand(const std::vector<std::string> &arguments, int seconds) {
  auto opened = base::openService("open");
  if (!opened.ok()) {
    return -static_cast<int>(opened.status());
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  auto request = broker.commandRequest();
  auto list = request.initArguments(static_cast<unsigned>(arguments.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    list.set(index, arguments[index].c_str());
  }
  auto answer = request.send().wait();
  if (!answer.ok()) {
    return -static_cast<int>(answer.status());
  }
  auto process = answer.handles.process.take();
  long code = -1;
  for (int waited = 0; !process.tryExitCode(&code) && (waited < seconds * 100); ++waited) {
    usleep(10'000);
  }
  return static_cast<int>(code);
}

// An installed bundle that is a Linux tool runs its command in a guest of its own, started by its
// path as from a shell or by the Open service, which sees the folder and reaches the host its
// manifest declares and the person allowed. It keeps the image it was made with, and is deleted
// with its files but not its answers.
int testLinuxTool(SharedFolders &folders) {
  int failures = 0;
  auto complain = [&](const char *what, int status, const std::string &output,
                      const std::string &errors) {
    base::logError("Linux: %s exited with %d and printed \"%s%s\".", what, status, output.c_str(),
                   errors.c_str());
    ++failures;
  };
  std::string output, errors;
  // One a run stopped before its end left.
  (void)runLinux({"--remove", kToolProgram}, output, 60, nullptr, &errors);
  output.clear();
  errors.clear();

  auto status = runLinux({"--tool", kToolProgram}, output, 60, nullptr, &errors);
  if ((status != 1) || (errors.find("is not an installed Linux tool.") == std::string::npos)) {
    complain("a Linux tool that is not installed", status, output, errors);
  }
  if (!installLinuxTool("system") || !folders.answer(true, true)) {
    base::logError("Linux: the suite's tool could not be installed (%s).", strerror(errno));
    return failures + 1;
  }
  auto said = [](const std::string &given, const char *desktop = "0") {
    return kAlone + "\nfor one\n" + given + "\nLinuxAlone\napart\nREFUSED\n" + desktop + "\n";
  };
  output.clear();
  errors.clear();
  status = runLinux({"one", "--list"}, output, 180, nullptr, &errors, kAlone, kToolProgram);
  if ((status != 0) || (output != said("one --list"))) {
    complain("a Linux tool run by its path", status, output, errors);
  }
  // As zsh starts one typed in another case.
  output.clear();
  errors.clear();
  status =
      runLinux({"--tool", "/User/Apps/SuiteTool/suitetool"}, output, 60, nullptr, &errors, kAlone);
  if ((status != 0) || (output != said(""))) {
    complain("a Linux tool named in another case", status, output, errors);
  }
  // Declined the host's commands since, as the Privacy page does.
  output.clear();
  errors.clear();
  if (!folders.answer(true, true, false)) {
    ++failures;
  }
  status = runLinux({"--tool", kToolProgram}, output, 60, nullptr, &errors, kAlone);
  if ((status != 0) || (output != said("", "127"))) {
    complain("a Linux tool declined the host's commands", status, output, errors);
  }
  output.clear();
  errors.clear();
  status = runLinux(
      {"--environment", "system", "sh", "-c", kAsApplication + "AccessProbe service stats"}, output,
      60, nullptr, &errors);
  if ((status != 127) || (errors.find("Settings > Privacy") == std::string::npos)) {
    complain("an application declined the host's commands", status, output, errors);
  }
  status = openCommand({kToolProgram, "two"}, 60);
  if ((status != 0) || (readFile(kAlone + "/tool.txt") != "two\n")) {
    complain("a Linux tool the Open service opened", status, readFile(kAlone + "/tool.txt"), "");
  }
  output.clear();
  errors.clear();
  status = runLinux({"--list"}, output, 30, nullptr, &errors);
  if ((status != 0) || (output.find(kToolProgram + "  system  running\n") == std::string::npos)) {
    complain("linux --list with a Linux tool", status, output, errors);
  }

  // A manifest changed is asked about again, unless what was answered is kept without a stamp.
  if (!installLinuxTool("debian:13") || !folders.answer(true, true)) {
    base::logError("Linux: the suite's tool could not be changed (%s).", strerror(errno));
    ++failures;
  }
  output.clear();
  errors.clear();
  status = runLinux({}, output, 60, nullptr, &errors, "/", kToolProgram);
  if ((status != 1) || (errors.find("has files made with system") == std::string::npos)) {
    complain("a Linux tool whose image changed", status, output, errors);
  }
  output.clear();
  errors.clear();
  status = runLinux({"--remove", "/User/Apps/suitetool/SUITETOOL"}, output, 60, nullptr, &errors);
  if ((status != 0) || (access(kToolState.c_str(), F_OK) == 0) ||
      (readFile(kApprovals).find(kToolProgram) == std::string::npos)) {
    complain("deleting a Linux tool's guest", status, output, errors);
  }
  std::error_code ignored;
  std::filesystem::remove_all(kTool, ignored);
  return failures;
}

// An answer from Docker's engine: its status, headers and body, the chunks of one sent in chunks
// joined.
struct DockerAnswer {
  int status = 0;
  std::string headers;
  std::string body;
};

// A connection to Docker's socket, /dev/docker, which sends requests and reads their answers.
class DockerClient {
public:
  DockerClient() {
    socket_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un address = {};
    address.sun_family = AF_UNIX;
    strcpy(address.sun_path, "/dev/docker");
    if ((socket_ >= 0) &&
        connect(socket_, reinterpret_cast<sockaddr *>(&address), sizeof(address))) {
      base::logError("Docker: /dev/docker could not be connected to: %s.", strerror(errno));
      close(socket_);
      socket_ = -1;
    }
  }
  ~DockerClient() {
    if (socket_ >= 0) {
      close(socket_);
    }
  }

  int socket() const { return socket_; }

  // Sends a request with `body` as JSON, or as `type` when it names one, and reads its answer.
  bool ask(const std::string &method, const std::string &path, const std::string &body,
           DockerAnswer &answer, int seconds, const std::string &type = "application/json",
           const std::string &headers = {}) {
    deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    auto request = method + " /v1.47" + path + " HTTP/1.1\r\nHost: docker\r\n" + headers;
    if (!body.empty()) {
      request +=
          "Content-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    }
    request += "\r\n" + body;
    if (!send(request) || !line(answer.headers, "\r\n\r\n")) {
      return false;
    }
    answer.status = atoi(answer.headers.c_str() + answer.headers.find(' ') + 1);
    answer.body.clear();
    auto field = [&](const char *name) {
      auto at = answer.headers.find(std::string("\r\n") + name + ": ");
      return (at == std::string::npos) ? std::string()
                                       : answer.headers.substr(at + strlen(name) + 4,
                                                               answer.headers.find("\r\n", at + 2) -
                                                                   at - strlen(name) - 4);
    };
    if (answer.status == 101) {
      return true;
    }
    if (field("Transfer-Encoding") == "chunked") {
      for (;;) {
        std::string size;
        if (!line(size, "\r\n")) {
          return false;
        }
        auto count = strtoul(size.c_str(), nullptr, 16);
        std::string chunk;
        if (!take(count + 2, chunk)) {
          return false;
        }
        if (!count) {
          return true;
        }
        answer.body += chunk.substr(0, count);
      }
    }
    return take(strtoul(field("Content-Length").c_str(), nullptr, 10), answer.body);
  }

  bool send(const std::string &bytes) {
    for (size_t sent = 0; sent < bytes.size();) {
      auto count = ::send(socket_, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
      if (count <= 0) {
        return false;
      }
      sent += static_cast<size_t>(count);
    }
    return true;
  }

  // Reads until the other end has ended its sending.
  bool rest(std::string &into, int seconds) {
    deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (fill()) {
    }
    into += std::exchange(buffered_, {});
    return ended_;
  }

private:
  bool fill() {
    pollfd waiting = {socket_, POLLIN, 0};
    while (std::chrono::steady_clock::now() < deadline_) {
      if (poll(&waiting, 1, 100) <= 0) {
        continue;
      }
      char buffer[64 << 10];
      auto count = recv(socket_, buffer, sizeof(buffer), 0);
      if (count <= 0) {
        ended_ = true;
        return false;
      }
      buffered_.append(buffer, static_cast<size_t>(count));
      return true;
    }
    return false;
  }

  // Takes what is buffered up to and including `end`.
  bool line(std::string &into, const char *end) {
    for (;;) {
      auto at = buffered_.find(end);
      if (at != std::string::npos) {
        into = buffered_.substr(0, at + strlen(end));
        buffered_.erase(0, at + strlen(end));
        return true;
      }
      if (!fill()) {
        return false;
      }
    }
  }

  bool take(size_t count, std::string &into) {
    while (buffered_.size() < count) {
      if (!fill()) {
        return false;
      }
    }
    into += buffered_.substr(0, count);
    buffered_.erase(0, count);
    return true;
  }

  int socket_ = -1;
  std::string buffered_;
  bool ended_ = false;
  std::chrono::steady_clock::time_point deadline_;
};

// What a container wrote, from its logs' frames: each a byte for the stream, three of nothing, a
// 32-bit length in network order and the bytes.
std::string unframed(const std::string &frames) {
  std::string out;
  for (size_t at = 0; at + 8 <= frames.size();) {
    auto length = (uint32_t{static_cast<uint8_t>(frames[at + 4])} << 24) |
                  (uint32_t{static_cast<uint8_t>(frames[at + 5])} << 16) |
                  (uint32_t{static_cast<uint8_t>(frames[at + 6])} << 8) |
                  uint32_t{static_cast<uint8_t>(frames[at + 7])};
    out += frames.substr(at + 8, length);
    at += 8 + length;
  }
  return out;
}

// Docker's engine runs in Linux and is reached at /dev/docker: it loads an image made of the
// image's userland, and a container of it binds a shared folder through /Home, publishes a port
// the host reaches on its loopback, looks a name up and writes to a shared folder; a container
// binding a declined folder is refused; an exec carries its input's end and its output both ways
// on an upgraded connection; and with every container removed, the guest can pause.
int testLinuxDocker() {
  constexpr uint16_t kPublished = 8125;
  int failures = 0;
  auto fail = [&](const char *what, const DockerAnswer &answer) {
    base::logError("Docker: %s answered %d: %s%s", what, answer.status, answer.headers.c_str(),
                   answer.body.c_str());
    ++failures;
  };

  DockerClient client;
  DockerAnswer answer;
  if (!client.ask("GET", "/_ping", {}, answer, 120) || (answer.status != 200) ||
      (answer.body != "OK")) {
    fail("GET /_ping", answer);
    return failures;
  }
  // A second request on the same connection.
  if (!client.ask("GET", "/version", {}, answer, 30) || (answer.status != 200) ||
      (answer.body.find("\"Os\":\"linux\"") == std::string::npos)) {
    fail("GET /version", answer);
  }

  // An image of one layer, BusyBox and the C library from the image's userland, as `docker save`
  // writes one.
  std::string archive, errors;
  auto status = runLinux(
      {"sh", "-c",
       "set -e; rm -rf /tmp/image; mkdir /tmp/image; cd /tmp/image; m=$(uname -m); "
       "tar -cf layer.tar -C / bin/busybox bin/sh bin/cat bin/sleep usr/bin/nc usr/bin/nslookup "
       "lib/ld-musl-$m.so.1 lib/libc.musl-$m.so.1; layer=$(sha256sum layer.tar | cut -d' ' -f1); "
       "case $m in aarch64) arch=arm64;; *) arch=amd64;; esac; "
       "printf '{\"architecture\":\"%s\",\"os\":\"linux\",\"config\":{\"Env\":[\"PATH=/usr/"
       "sbin:/usr/bin:/sbin:/bin\"]},\"rootfs\":{\"type\":\"layers\",\"diff_ids\":["
       "\"sha256:%s\"]}}' $arch $layer > config.json; "
       "printf '[{\"Config\":\"config.json\",\"RepoTags\":[\"desktop-test:1\"],\"Layers\":["
       "\"layer.tar\"]}]' > manifest.json; tar -cf - manifest.json config.json layer.tar; "
       "cd /; rm -r /tmp/image"},
      archive, 120, nullptr, &errors);
  if (status || (archive.size() < (256 << 10))) {
    base::logError("Docker: the image could not be made: %d, %zu bytes, \"%s\".", status,
                   archive.size(), errors.c_str());
    return failures + 1;
  }
  if (!client.ask("POST", "/images/load?quiet=1", archive, answer, 120, "application/x-tar") ||
      (answer.status != 200) || (answer.body.find("desktop-test:1") == std::string::npos)) {
    fail("POST /images/load", answer);
    return failures;
  }

  // Creates and starts the container `name` of the image, running `command` with `host` JSON for
  // its HostConfig, and says whether it could.
  auto start = [&](const std::string &name, const std::string &command, const std::string &host) {
    auto body = R"({"Image":"desktop-test:1","Cmd":["sh","-c",")" + command +
                R"("],"ExposedPorts":{"80/tcp":{}},"HostConfig":)" + host + "}";
    DockerAnswer created;
    if (!client.ask("POST", "/containers/create?name=" + name, body, created, 60) ||
        (created.status != 201)) {
      fail(("creating " + name).c_str(), created);
      return false;
    }
    DockerAnswer started;
    if (!client.ask("POST", "/containers/" + name + "/start", {}, started, 60) ||
        (started.status != 204)) {
      fail(("starting " + name).c_str(), started);
      return false;
    }
    return true;
  };
  // Waits for a container to end, and says what it wrote, or nothing if it failed.
  auto ended = [&](const std::string &name) -> std::optional<std::string> {
    DockerAnswer waited, logs;
    if (!client.ask("POST", "/containers/" + name + "/wait", {}, waited, 60) ||
        (waited.status != 200) || (waited.body.find("\"StatusCode\":0") == std::string::npos) ||
        !client.ask("GET", "/containers/" + name + "/logs?stdout=1&stderr=1", {}, logs, 30) ||
        (logs.status != 200)) {
      fail(("waiting for " + name).c_str(), waited.status == 200 ? logs : waited);
      return std::nullopt;
    }
    return unframed(logs.body);
  };
  auto removeContainer = [&](const std::string &name) {
    DockerAnswer removed;
    if (!client.ask("DELETE", "/containers/" + name + "?force=1", {}, removed, 60) ||
        (removed.status != 204)) {
      fail(("removing " + name).c_str(), removed);
    }
  };

  // A server in a container, of a shared folder bound through /Home, at a port the host reaches.
  if (start("desktop-served", "while :; do nc -l -p 80 < /www/hello.txt; done",
            R"({"Binds":["/Home/LinuxShared:/www:ro"],"PortBindings":{"80/tcp":[{"HostPort":")" +
                std::to_string(kPublished) + R"("}]}})")) {
    // Docker's proxy listens before nc does, and ends a connection it cannot pass on at once.
    std::string received;
    bool connected = false;
    for (int tries = 0; tries < 60 && received.empty(); ++tries) {
      if (tries) {
        sleep(1);
      }
      auto socket = connectWhenListening(kPublished, 60);
      if (socket < 0) {
        break;
      }
      connected = true;
      (void)exchange(socket, {}, received, 30);
      close(socket);
    }
    if (received != "from the host\n") {
      base::logError("Docker: the published port %s, and gave \"%s\".",
                     connected ? "failed" : "could not be connected to", received.c_str());
      ++failures;
    }
    removeContainer("desktop-served");
  }

  // A container looks a name up at its bridge, and writes to a shared folder.
  (void)unlink((kShared + "/written").c_str());
  if (start("desktop-names",
            "nslookup localhost >/dev/null && echo looked up; echo from a container > "
            "/out/written",
            R"({"Binds":[")" + kShared + R"(:/out"]})")) {
    auto wrote = ended("desktop-names");
    if (wrote && (*wrote != "looked up\n")) {
      base::logError("Docker: the container wrote \"%s\", expecting \"looked up\".",
                     wrote->c_str());
      ++failures;
    }
    if (readFile(kShared + "/written") != "from a container\n") {
      base::logError("Docker: the host read \"%s\" from what a container wrote to a shared "
                     "folder.",
                     readFile(kShared + "/written").c_str());
      ++failures;
    }
    removeContainer("desktop-names");
  }

  // A folder Linux may not use is refused, and the connection goes on.
  if (!client.ask("POST", "/containers/create?name=desktop-declined",
                  R"({"Image":"desktop-test:1","HostConfig":{"Binds":[")" + kDeclined +
                      R"(/sub:/x"]}})",
                  answer, 30) ||
      (answer.status != 403) ||
      (answer.body.find(kDeclined + "/sub is not shared with Linux.") == std::string::npos)) {
    fail("creating a container binding a declined folder", answer);
  }

  // An exec on an upgraded connection: its input's end reaches it, and its output and end come
  // back.
  if (start("desktop-exec", "sleep 60", "{}")) {
    DockerAnswer exec;
    if (!client.ask("POST", "/containers/desktop-exec/exec",
                    R"({"Cmd":["cat"],"AttachStdin":true,"AttachStdout":true})", exec, 30) ||
        (exec.status != 201)) {
      fail("creating an exec", exec);
    } else {
      auto id = exec.body.substr(exec.body.find("\"Id\":\"") + 6, 64);
      DockerClient upgraded;
      DockerAnswer switched;
      std::string output;
      if (!upgraded.ask("POST", "/exec/" + id + "/start", R"({"Detach":false,"Tty":false})",
                        switched, 30, "application/json",
                        "Connection: Upgrade\r\nUpgrade: tcp\r\n") ||
          (switched.status != 101) || !upgraded.send("through cat\n") ||
          shutdown(upgraded.socket(), SHUT_WR) || !upgraded.rest(output, 30) ||
          (unframed(output) != "through cat\n")) {
        base::logError("Docker: an exec on an upgraded connection answered %d and gave \"%s\".",
                       switched.status, unframed(output).c_str());
        ++failures;
      }
    }
    removeContainer("desktop-exec");
  }
  return failures;
}
} // namespace

int testGuests() { return runGuestTest({}, 60); }

// Whether the guest is saved, in at most 180 seconds: its worker has ended and left its state. A
// debug build under nested virtualization can take more than a minute to fall idle.
bool linuxSaved() {
  for (int waited = 0; waited < 1800; ++waited) {
    if ((guestPages() < 0) && (access(kGuestState, F_OK) == 0)) {
      return true;
    }
    usleep(100000);
  }
  return false;
}

// Whether the machine has drivers/testgpu's GPU, which Linux's programs then reach.
bool linuxHasGpu() {
  return base::commandLineOption("software").value_or("").find("testgpu") != std::string::npos;
}

// What linux/gputest.c prints for a program that uses the GPU.
int testLinuxGpu() {
  if (!linuxHasGpu()) {
    base::logInfo("Linux: the GPU skipped. This machine has no test GPU.");
    return 0;
  }
  std::error_code error;
  std::filesystem::copy_file("/User/Fixtures/gputest", kShared + "/gputest",
                             std::filesystem::copy_options::overwrite_existing, error);
  if (error) {
    base::logError("Linux: its GPU test could not be copied: %s.", error.message().c_str());
    return 1;
  }
  auto started = std::chrono::steady_clock::now();
  auto failures = expectLinux(
      {"sh", "-c", "cp " + kShared + "/gputest /tmp && chmod 755 /tmp/gputest && /tmp/gputest"}, 0,
      "ok\n", 120);
  base::logInfo("Linux: its programs used the GPU for %lld ms.",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now() - started)
                                           .count()));
  return failures;
}

// What the compositor lists the window of Linux's called `title` as, and with `close`, asks it and
// every other window to close.
std::optional<automation::Window> linuxWindow(const char *title, bool close = false) {
  base::Executor executor;
  std::optional<automation::Window> found;
  executor.spawn([](base::Executor &executor, const char *title, bool close,
                    std::optional<automation::Window> &found) -> base::Task {
    automation::Desktop desktop(executor);
    std::vector<automation::Window> windows;
    if (co_await desktop.open() == SystemCallError::kSuccess &&
        (co_await desktop.windows(windows) == SystemCallError::kSuccess)) {
      for (const auto &window : windows) {
        if ((window.title == title) && (window.application == applications::kLinux)) {
          found = window;
        }
      }
    }
    if (close) {
      if (auto opened = co_await base::openService(executor, "windows"); opened.ok()) {
        base::rpc::Client transport(executor, opened.handles.service.take(),
                                    rpc::Compositor::kInterfaceId);
        rpc::Compositor::Client compositor(transport);
        transport.start();
        (void)co_await compositor.closeAllRequest().send();
        transport.stop();
      }
    }
    executor.stop();
  }(executor, title, close, found));
  executor.run();
  executor.drain();
  return found;
}

// Closes the windows of Linux's an earlier boot from the same volume left, which are asleep
// (services/restore.md), so that those listed are this one's.
void closeLeftWindows() {
  auto opened = base::openService("windows");
  if (!opened.ok()) {
    return;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Compositor::kInterfaceId);
  rpc::Compositor::Client compositor(transport);
  auto listed = compositor.asleepRequest().send().wait();
  if (!listed.ok()) {
    return;
  }
  for (auto window : listed.results().getWindows()) {
    if (window.getApplication() == applications::kLinux) {
      auto closing = compositor.closeAsleepRequest();
      closing.setWindow(window.getWindow());
      (void)closing.send().wait();
    }
  }
}

// Closes the window of Linux's called `title`. Every window is asked to close as when the computer
// stops, which Linux's programs hear of only where windows are not to come back.
int closeLinuxWindow(const char *title) {
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.windows", error);
  if (!store || !store->set("restore", settings::Value(false), error) || !store->save(error)) {
    base::logError("Linux: the window settings could not be changed: %s.", error.format().c_str());
    return 1;
  }
  int failures = 0;
  // The setting takes a moment to reach the guest.
  for (int tries = 0; linuxWindow(title, true); ++tries) {
    if (tries == 100) {
      base::logError("Linux: a program's window stayed once asked to close.");
      ++failures;
      break;
    }
    usleep(100'000);
  }
  if (!store->reset("restore", error) || !store->save(error)) {
    base::logError("Linux: the window settings could not be put back: %s.", error.format().c_str());
    ++failures;
  }
  return failures;
}

// Waits for the window of Linux's called `title` to have a status that interrupts, whose line it
// returns, and presses the status's first button.
std::string pressLinuxButton(const char *title) {
  base::Executor executor;
  std::string line;
  executor.spawn([](base::Executor &executor, const char *title, std::string &line) -> base::Task {
    auto opened = co_await base::openService(executor, "windows");
    if (!opened.ok()) {
      executor.stop();
      co_return;
    }
    base::rpc::Client transport(executor, opened.handles.service.take(),
                                rpc::Compositor::kInterfaceId);
    rpc::Compositor::Client compositor(transport);
    transport.start();
    auto timer = base::Timer::create();
    for (int tries = 0; line.empty() && (tries < 100); ++tries) {
      auto listed = co_await compositor.statusesRequest().send();
      if (!listed.ok()) {
        break;
      }
      for (auto each : listed.results().getStatuses()) {
        auto status = each.getStatus();
        if ((each.getTitle() == title) && (status.getState() == ::StatusState::CRITICAL) &&
            status.getActions().size()) {
          line = status.getLine().cStr();
          auto pressed = compositor.showStatusRequest();
          pressed.setWindow(each.getWindow());
          pressed.setSerial(each.getSerial());
          pressed.setAnswer(::StatusAnswer::ACTION);
          pressed.setAction(status.getActions()[0].getId());
          (void)co_await pressed.send();
          break;
        }
      }
      if (line.empty()) {
        timer.setAfter(std::chrono::milliseconds(100));
        (void)co_await base::Awaitable(executor, timer.handle());
      }
    }
    transport.stop();
    executor.stop();
  }(executor, title, line));
  executor.run();
  executor.drain();
  return line;
}

// A program in Linux that draws in shared memory, linux/windowtest.c, has a window here, which is
// one of Linux's, and ends when the window is asked to close, as the window then does. Its critical
// notification is that window's status, whose button it hears of. And what Linux opens that nothing
// here does is told so.
int testLinuxWindow() {
  constexpr char kTitle[] = "Linux window test";
  constexpr char kNotification[] = "Linux calling";
  std::error_code error;
  std::filesystem::copy_file("/User/Fixtures/windowtest", kShared + "/windowtest",
                             std::filesystem::copy_options::overwrite_existing, error);
  if (error) {
    base::logError("Linux: its window test could not be copied: %s.", error.message().c_str());
    return 1;
  }
  auto started = std::chrono::steady_clock::now();
  auto failures =
      expectLinux({"sh", "-c",
                   "cp " + kShared + "/windowtest /tmp && chmod 755 /tmp/windowtest && (setsid " +
                       "/tmp/windowtest '" + kTitle + "' '" + kNotification +
                       "' </dev/null >/tmp/window 2>&1 &) && while [ ! -s " +
                       "/tmp/window ]; do sleep 0.1; done; cut -d ' ' -f 1 /tmp/window"},
                  0, "shown\n", 60);
  base::logInfo("Linux: a program's window was shown after %lld ms.",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now() - started)
                                           .count()));
  if (auto line = pressLinuxButton(kTitle);
      line != std::string(kNotification) + ": Is anybody there?") {
    base::logError("Linux: a program's notification shows as \"%s\".", line.c_str());
    ++failures;
  }
  failures += expectLinux(
      {"sh", "-c",
       "while [ $(wc -l </tmp/window) -lt 2 ]; do sleep 0.1; done; tail -n 1 /tmp/window"},
      0, "pressed answer\n", 30);
  auto window = linuxWindow(kTitle);
  if (!window || (window->kind != automation::Kind::Window) || !window->shown) {
    base::logError("Linux: a program's window is %s.", !window ? "not listed" : "not on screen");
    ++failures;
  }
  failures += closeLinuxWindow(kTitle);
  failures += expectLinux({"tail", "-n", "1", "/tmp/window"}, 0, "closed\n", 30);
  return failures + expectLinux({"sh", "-c", "xdg-open nothing-opens:this 2>&1; echo $?"}, 0,
                                "xdg-open: nothing opens nothing-opens:this\n4\n", 30);
}

// The simulated gamepad (tools/bluetooth/gamepad.py), which Linux has as it has any game
// controller.
constexpr char kGamepadAddress[] = "c0:de:5c:00:00:03";
constexpr char kGamepadName[] = "Test Gamepad";

// Whether `bt` did what it was told, which it says why not of.
bool bluetooth(std::vector<std::string> arguments) {
  std::string output, errors;
  auto status =
      runLinux(std::move(arguments), output, 60, nullptr, &errors, "/", "/Desktop/Tools/bt");
  if (status != 0) {
    base::logInfo("Linux: bt exited with %d and printed \"%s%s\".", status, output.c_str(),
                  errors.c_str());
  }
  return status == 0;
}

// Linux tells its programs of a press on the gamepad, and what one writes to it reaches it.
int testLinuxGamepad() {
  auto port = bluetooth_test::controlPort(bluetooth_test::Simulated::kGamepad);
  if (!port) {
    return 0;
  }
  bluetooth_test::Peripheral gamepad(*port);
  if (!gamepad.valid()) {
    base::logError("Linux: the gamepad's control port would not connect.");
    return 1;
  }
  // Its names among Linux's devices, once every user may use them.
  auto find = std::string("named() { grep -l '") + kGamepadName +
              "' /sys/class/$1/*/device/$2 2>/dev/null | cut -d / -f 5; }; "
              "until raw=$(named hidraw uevent) && [ \"$raw\" ] && [ -w /dev/$raw ]; do "
              "sleep 0.1; done; event=$(named input name | grep event); "
              "until [ -r /dev/input/$event ]; do sleep 0.1; done; ";
  // Pressed until it has been read: Linux has nothing of the gamepad while no program has it open.
  std::atomic<bool> read = false;
  std::thread pressing([&] {
    while (!read) {
      gamepad.ask("report 1 128 128 128 128 8");
      usleep(100'000);
      gamepad.ask("report 0 128 128 128 128 8");
      usleep(100'000);
    }
  });
  // Each of Linux's events ends with a type, here a key's, a code, here the first button's, and a
  // value.
  auto failures = expectLinux(
      {"sh", "-c",
       find + "dd if=/dev/input/$event bs=24 count=16 2>/dev/null | od -A n -v -t u2 -w24 | "
              "awk '{ print $9, $10, $11 }' | grep -m 1 '^1 .* 1$'"},
      0, "1 304 1\n", 60);
  read = true;
  pressing.join();
  failures += expectLinux({"sh", "-c", find + "printf '\\2\\125' >/dev/$raw"}, 0, "", 60);
  auto written = gamepad.ask("written");
  for (int tries = 0; (written != "ok 85") && (tries < 50); ++tries) {
    usleep(100'000);
    written = gamepad.ask("written");
  }
  if (written != "ok 85") {
    base::logError("Linux: what it wrote to the gamepad arrived as \"%s\".", written.c_str());
    ++failures;
  }
  return failures;
}

// A gamepad paired while Linux runs is there for its programs, until testLinuxGamepadLeaves.
int testLinuxGamepadComes() {
  if (!bluetooth_test::controlPort(bluetooth_test::Simulated::kGamepad)) {
    base::logInfo("Linux: the gamepad skipped. This run has none.");
    return 0;
  }
  (void)bluetooth({"forget", kGamepadAddress});
  auto paired = false;
  for (int tries = 0; !paired && (tries < 5); ++tries) {
    paired = bluetooth({"scan", "4"}) && bluetooth({"pair", kGamepadAddress, "random"});
  }
  if (!paired) {
    base::logError("Linux: the gamepad would not pair.");
    return 1;
  }
  return testLinuxGamepad();
}

int testLinuxGamepadLeaves() {
  if (!bluetooth_test::controlPort(bluetooth_test::Simulated::kGamepad)) {
    return 0;
  }
  if (!bluetooth({"forget", kGamepadAddress})) {
    base::logError("Linux: the gamepad would not be forgotten.");
    return 1;
  }
  return expectLinux({"sh", "-c",
                      "while [ \"$(ls -d /dev/hidraw* /dev/input/* 2>/dev/null)\" ]; do "
                      "sleep 0.1; done; ls -A /run/udev/data"},
                     0, "", 30);
}

// Leaves a program running that holds a context on the GPU.
int holdLinuxGpu() {
  return expectLinux(
      {"sh", "-c",
       "cp " + kShared +
           "/gputest /tmp && chmod 755 /tmp/gputest && rm -f /tmp/gpugo /tmp/gpuheld && mkfifo "
           "/tmp/gpugo && "
           "(setsid /tmp/gputest hold 0<>/tmp/gpugo >/tmp/gpuheld 2>&1 &) && while [ ! -s "
           "/tmp/gpuheld ]; do sleep 0.1; done; cat /tmp/gpuheld"},
      0, "held\n", 30);
}

// Has that program use its context again, which is then as `expected` says.
int expectLinuxGpu(const char *expected) {
  auto printed = std::string("held\n") + expected + "\n";
  return expectLinux({"sh", "-c",
                      "echo >/tmp/gpugo; while [ $(wc -l </tmp/gpuheld) -lt 2 ]; do sleep 0.1; "
                      "done; cat /tmp/gpuheld"},
                     0, printed.c_str(), 60);
}

// A guest whose programs hold contexts on the GPU pauses and is not saved, and they go on drawing
// once it resumes. With system.linux as testLinuxSaves has it.
int testLinuxHoldsGpu() {
  auto failures = holdLinuxGpu();
  for (int waited = 0; !guestPaused().value_or(false); ++waited) {
    if (waited == 120) {
      base::logError("Linux: the guest did not pause while a program held the GPU.");
      return failures + 1;
    }
    sleep(1);
  }
  // Longer than saveAfter.
  sleep(20);
  if ((guestPages() < 0) || (access(kGuestState, F_OK) == 0)) {
    base::logError("Linux: the guest was saved while a program held the GPU.");
    ++failures;
  }
  return failures + expectLinuxGpu("works");
}

// Linux is saved once it has gone unused for as long as system.linux says, holding no memory then,
// and the next command resumes it with what it had in memory, a program in it still holding the
// files it opened in a shared folder and the one it maps, and its stolen time, `stolen` by now,
// going on from what it was. Without that state, the next resumes the state Linux was saved in as
// it first started.
int testLinuxSaves(unsigned long long stolen) {
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.linux", error);
  if (!store || !store->set("pauseAfter", settings::Value(5.0), error) ||
      !store->set("saveAfter", settings::Value(0.25), error) || !store->save(error)) {
    base::logError("Linux: its settings could not be changed: %s.", error.format().c_str());
    return 1;
  }
  auto failures = expectLinux({"sh", "-c", "echo kept > /tmp/saved"}, 0, "", 30);
  // A program left running holds two files in a shared folder open, one that Linux maps, and reads
  // the other once told to through a FIFO, after the guest has resumed.
  std::string mapped(2 << 20, 'x');
  mapped += "tail";
  if (!writeFile(kShared + "/held.txt", "held across a save\n") ||
      !writeFile(kShared + "/mapped.bin", mapped)) {
    base::logError("Linux: the files to hold could not be written (%s).", strerror(errno));
    ++failures;
  }
  failures += expectLinux(
      {"sh", "-c",
       "cd " + kShared +
           " && mkfifo /tmp/go && tail -c 4 mapped.bin && echo && (setsid sh -c 'exec 3<held.txt "
           "4<mapped.bin; read go </tmp/go; cat <&3 >/tmp/read.new; mv /tmp/read.new /tmp/read' "
           "</dev/null >/dev/null 2>&1 &)"},
      0, "tail\n", 30);
  auto milliseconds = [](std::chrono::steady_clock::time_point since) {
    return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - since)
                                      .count());
  };
  if (!linuxSaved()) {
    base::logError("Linux: the guest was not saved.");
    ++failures;
  } else {
    auto started = std::chrono::steady_clock::now();
    failures += expectLinux({"cat", "/tmp/saved"}, 0, "kept\n", 60);
    base::logInfo("Linux: resumed what it saved in %lld ms.", milliseconds(started));

    failures += testLinuxStolenTime(stolen);
    failures += testLinuxGamepad();
    failures += testLinuxGamepadLeaves();
    failures += expectLinux({"sh", "-c",
                             "echo >/tmp/go; while [ ! -e /tmp/read ]; do sleep 0.1; done; "
                             "cat /tmp/read; tail -c 4 " +
                                 kShared + "/mapped.bin"},
                            0, "held across a save\ntail", 60);
    if (access(kGuestState, F_OK) == 0) {
      base::logError("Linux: the guest kept its saved state after it resumed.");
      ++failures;
    }
    if (linuxHasGpu()) {
      failures += testLinuxHoldsGpu();
    }
    if (!linuxSaved()) {
      base::logError("Linux: the guest was not saved a second time.");
      ++failures;
    } else {
      unlink(kGuestState);
      started = std::chrono::steady_clock::now();
      failures += expectLinux({"test", "-e", "/tmp/saved"}, 1, "", 60);
      base::logInfo("Linux: resumed as it first started in %lld ms.", milliseconds(started));
    }
  }
  if (!store->reset("pauseAfter", error) || !store->reset("saveAfter", error) ||
      !store->save(error)) {
    base::logError("Linux: its settings could not be reset: %s.", error.format().c_str());
    ++failures;
  }
  return failures;
}

// Left by a run of `linux` with the guest running, which the computer's next stop saves and the
// boot after a restart resumes (testLinuxRestarted).
constexpr char kRestarted[] = "/User/State/LinuxRestarted";
// Left by leaveWaiting() with a command waiting on a terminal, for expectWaiting().
constexpr char kWaiting[] = "/User/State/LinuxWaiting";

// Runs `linux` on a terminal, as in one Terminal window each time, with a command that waits for a
// line. Returns the other end of the terminal, or -1.
int startWaiting(pid_t &pid) {
  char program[] = "linux", option[] = "--environment", system[] = "system", shell[] = "sh",
       flag[] = "-c", script[] = "printf ready; read line; echo \"got $line\"; exit 7";
  char *arguments[] = {program, option, system, shell, flag, script, nullptr};
  char window[] = "TERM_SESSION_ID=suite";
  char *environment[] = {window, nullptr};
  int master = -1, slave = -1;
  if (openpty(&master, &slave, nullptr, nullptr, nullptr)) {
    return -1;
  }
  (void)fcntl(master, F_SETFD, FD_CLOEXEC);
  (void)fcntl(master, F_SETFL, O_NONBLOCK);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addchdir(&actions, "/");
  for (auto descriptor : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
    posix_spawn_file_actions_adddup2(&actions, slave, descriptor);
  }
  auto error = posix_spawn(&pid, "/Desktop/Tools/linux", &actions, nullptr, arguments, environment);
  posix_spawn_file_actions_destroy(&actions);
  close(slave);
  if (error) {
    close(master);
    return -1;
  }
  return master;
}

// Reads what `linux` prints until it has printed `expected`.
bool printsOn(int master, std::string_view expected, std::string &printed, int seconds) {
  for (int waited = 0; waited < seconds * 100; ++waited) {
    char buffer[256];
    for (ssize_t bytes; (bytes = read(master, buffer, sizeof(buffer))) > 0;) {
      printed.append(buffer, static_cast<size_t>(bytes));
    }
    if (printed.find(expected) != std::string::npos) {
      return true;
    }
    usleep(10'000);
  }
  return false;
}

// Leaves a command waiting for a line on a terminal, which it keeps in Linux as the guest is saved.
int leaveWaiting() {
  pid_t pid = 0;
  std::string printed;
  // Held until the suite ends.
  auto master = startWaiting(pid);
  if ((master < 0) || !printsOn(master, "ready", printed, 30)) {
    base::logError("Linux: a command could not be left waiting on a terminal: \"%s\".",
                   printed.c_str());
    return 1;
  }
  if (!writeFile(kWaiting, "")) {
    base::logError("Linux: %s could not be written (%s).", kWaiting, strerror(errno));
    return 1;
  }
  return 0;
}

// The same command on the same terminal goes on after a restart, rather than starting again.
int expectWaiting() {
  pid_t pid = 0;
  std::string printed;
  auto master = startWaiting(pid);
  constexpr std::string_view kLine = "again\n";
  auto went = (master >= 0) &&
              (write(master, kLine.data(), kLine.size()) == static_cast<ssize_t>(kLine.size())) &&
              printsOn(master, "got again", printed, 60);
  int status = 0;
  for (int waited = 0; went && (waitpid(pid, &status, WNOHANG) != pid); ++waited) {
    if (waited == 3000) {
      (void)kill(pid, SIGKILL);
      (void)waitpid(pid, &status, 0);
      break;
    }
    usleep(10'000);
  }
  if (master >= 0) {
    close(master);
  }
  if (!went || (printed.find("ready") != std::string::npos) || !WIFEXITED(status) ||
      (WEXITSTATUS(status) != 7)) {
    base::logError("Linux: a command did not go on where it was on its terminal: it printed "
                   "\"%s\" and ended with %#x.",
                   printed.c_str(), status);
    return 1;
  }
  return 0;
}

int testLinux() {
  (void)unlink(kRestarted);
  (void)unlink(kWaiting);
  if (access("/User/Apps/Linux/Kernel", F_OK)) {
    base::logInfo("Linux: skipped. It is not installed.");
    return 0;
  }
  if (emulatedWithOthers()) {
    base::logInfo("Linux: skipped. QEMU runs guests reliably only with smp=1 on the command line.");
    return 0;
  }
  // A disk of its own, which Linux gives a file system and on which no environment is installed,
  // unless a guest runs already.
  constexpr char kDisk[] = "/User/State/Linux/Disk.img"; // vmmanager.h's kLinuxDisk
  if ((guestPages() < 0) && unlink(kDisk) && (errno != ENOENT)) {
    base::logError("Linux: its disk could not be removed: %s.", strerror(errno));
    return 1;
  }
  closeLeftWindows();
  // Shared before the first starts the guest, where the computer can run one.
  SharedFolders folders;
  if (!folders.shared()) {
    return 1;
  }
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
  failures += testLinuxFolders(folders);
  failures += testLinuxChanges();
  failures += testLinuxMapped();
  failures += testLinuxHome();
  failures += testLinuxNetwork();
  failures += testLinuxZone();
  failures += testLinuxServers();
  std::string image;
  failures += testLinuxEnvironments(image);
  failures += testLinuxDesktop();
  failures += testLinuxIsolated(folders, image);
  failures += testLinuxTool(folders);
  failures += testLinuxGpu();
  failures += testLinuxWindow();
  failures += testLinuxMemory();
  failures += testLinuxShortage("at first");
  failures += testLinuxGrowth();
  failures += testLinuxShortage("having grown");
  unsigned long long stolen = 0;
  failures += testLinuxStolenTime(stolen);
  failures += testLinuxTerminated();
  failures += testLinuxDocker();

  // The agent is among Linux's processes, and Linux's kernel threads are not.
  auto seen = guestSeen(true);
  if (!seen ||
      std::find(seen->processes.begin(), seen->processes.end(), "agent") == seen->processes.end() ||
      std::find(seen->processes.begin(), seen->processes.end(), "kthreadd") !=
          seen->processes.end()) {
    base::logError("Linux: VmManager.guests listed %zu of the guest's processes, without the agent "
                   "or with the kernel's threads.",
                   seen ? seen->processes.size() : size_t{0});
    ++failures;
  }
  failures += testLinuxGamepadComes();
  failures += testLinuxSaves(stolen);

  // Left running for the computer's stop to save.
  failures += expectLinux({"sh", "-c", "echo kept across a restart > /tmp/restarted"}, 0, "", 30);
  if (linuxHasGpu()) {
    failures += holdLinuxGpu();
  }
  if (!writeFile(kRestarted, "")) {
    base::logError("Linux: %s could not be written (%s).", kRestarted, strerror(errno));
    ++failures;
  }
  return failures;
}

// On the boot after a restart that ended a run of `linux` (tools/run.py --power restart), the guest
// the computer saved as it stopped resumes with what it had in memory.
int testLinuxRestarted() {
  struct stat status = {};
  auto left = (stat(kRestarted, &status) == 0) && (time(nullptr) - status.st_mtime < 600);
  (void)unlink(kRestarted);
  auto waiting = unlink(kWaiting) == 0;
  if (!base::commandLineOption("previouslog") || !left) {
    base::logInfo("Linux restarted: skipped. No guest ran as the computer last restarted.");
    return 0;
  }
  if (access(kGuestState, F_OK) != 0) {
    base::logError("Linux: the guest was not saved as the computer stopped.");
    return 1;
  }
  SharedFolders folders;
  if (!folders.shared()) {
    return 1;
  }
  auto started = std::chrono::steady_clock::now();
  auto failures = expectLinux({"cat", "/tmp/restarted"}, 0, "kept across a restart\n", 120);
  if (waiting) {
    failures += expectWaiting();
  }
  if (linuxHasGpu()) {
    failures += expectLinuxGpu("lost");
  }
  base::logInfo("Linux: resumed what it saved as the computer stopped in %lld ms.",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now() - started)
                                           .count()));
  if (access(kGuestState, F_OK) == 0) {
    base::logError("Linux: the guest kept its saved state after it resumed.");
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
      base::logError("Linux: VmManager.guests did not list the guest.");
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
  base::logInfo("Linux: paused, holding %lld MB.",
                static_cast<long long>(guestPages() * 4096 >> 20));
  auto seen = guestSeen(false);
  if (!seen || (seen->total == 0)) {
    base::logError("Linux: VmManager.guests gave a paused guest no memory figures from Linux.");
    return 1;
  }
  // What it grew to, it unplugged as it paused.
  if (grownTo && (seen->bytes >= grownTo)) {
    base::logError("Linux: the guest paused with %llu MB, having grown to %llu.",
                   static_cast<unsigned long long>(seen->bytes >> 20),
                   static_cast<unsigned long long>(grownTo >> 20));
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
  // Last, since a command keeps the guest from pausing.
  return leaveWaiting();
}

// Guests of random code (fuzzing.md#guests).
int fuzzGuests(const std::string &seed, const std::string &guests) {
  return runGuestTest({"random", "--seed", seed, "--guests", guests},
                      60 + 5 * static_cast<int>(std::stoul(guests)));
}
} // namespace desktop

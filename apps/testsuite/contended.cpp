/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <array>
#include <atomic>
#include <barrier>
#include <base/log.h>
#include <cerrno>
#include <fcntl.h>
#include <functional>
#include <stdio.h>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

// Several threads making, renaming and removing one name at once. Each change is made whole before
// the next looks at the name, so what the losers hear is that the name exists or is gone, never
// that the volume failed. See services/files.md#changing-one-name-at-once.
namespace desktop::contended_test {
namespace {

constexpr size_t kThreads = 4;
constexpr int kRounds = 40;

struct Checks {
  const std::string &root;
  std::atomic<int> failures = 0;

  bool check(bool okay, const char *message, int error = 0) {
    if (!okay) {
      // Every round can fail the same way, so only the first few are worth a line.
      if (++failures <= 10) {
        desktop::base::logError("Contended names on %s: %s (errno %d).", root.c_str(), message,
                                error);
      }
    }
    return okay;
  }
};

void together(const std::function<void(size_t)> &each) {
  std::vector<std::thread> threads;
  for (size_t thread = 0; thread < kThreads; ++thread) {
    threads.emplace_back([&each, thread] { each(thread); });
  }
  for (auto &thread : threads) {
    thread.join();
  }
}

// A lock file, as programs without a better lock use one: whoever makes it has the lock, and
// removes it to let go. The file is new each time, whatever number the volume gives it, though
// others open the name as it goes.
void locksWithFile(Checks &checks) {
  auto path = checks.root + "/contended.lock";
  unlink(path.c_str());

  std::atomic<int> holders = 0;
  together([&](size_t thread) {
    for (int round = 0; round < kRounds; ++round) {
      int descriptor = -1;
      while ((descriptor = open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644)) < 0) {
        if (!checks.check(errno == EEXIST, "taking a lock file that exists did not say so",
                          errno)) {
          return;
        }
        struct stat held = {};
        checks.check(!lstat(path.c_str(), &held) || (errno == ENOENT),
                     "looking at a lock file failed", errno);
      }

      checks.check(++holders == 1, "two threads made one lock file");
      struct stat made = {};
      checks.check(!fstat(descriptor, &made) && !made.st_size, "a new lock file was not empty",
                   errno);
      auto text = std::to_string(thread) + " has it\n";
      checks.check(write(descriptor, text.data(), text.size()) == static_cast<ssize_t>(text.size()),
                   "writing a lock file failed", errno);
      close(descriptor);
      --holders;
      checks.check(!unlink(path.c_str()), "removing a lock file failed", errno);
    }
  });
}

// `attempt` made by every thread at once, round after round: one succeeds, and the others fail with
// `lost`. `after` puts things back between rounds.
void oneWins(Checks &checks, const char *what, int lost, const std::function<bool()> &attempt,
             const std::function<void()> &before, const std::function<void()> &after) {
  std::barrier start(kThreads);
  std::atomic<int> won = 0;
  std::barrier finish(kThreads, [&]() noexcept {
    checks.check(won == 1, what);
    won = 0;
    after();
    before();
  });

  before();
  together([&](size_t) {
    for (int round = 0; round < kRounds; ++round) {
      start.arrive_and_wait();
      if (attempt()) {
        ++won;
      } else {
        checks.check(errno == lost, what, errno);
      }
      finish.arrive_and_wait();
    }
  });
  after();
}

void makesOnce(Checks &checks) {
  auto path = checks.root + "/contended-name";
  auto nothing = [] {};
  unlink(path.c_str());

  oneWins(
      checks, "making one file at once did not give one the file and the others EEXIST", EEXIST,
      [&] {
        auto made = open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644);
        return (made >= 0) && !close(made);
      },
      nothing, [&] { unlink(path.c_str()); });

  oneWins(
      checks, "making one directory at once did not give one it and the others EEXIST", EEXIST,
      [&] { return !mkdir(path.c_str(), 0755); }, nothing, [&] { rmdir(path.c_str()); });

  oneWins(
      checks, "removing one file at once did not remove it once and give the others ENOENT", ENOENT,
      [&] { return !unlink(path.c_str()); },
      [&] { close(open(path.c_str(), O_CREAT | O_WRONLY, 0644)); }, [&] { unlink(path.c_str()); });
}

// Saving one file from every thread at once, as programs do: each writes a file of its own and
// renames it into place, and every rename works, whether or not another came first.
void replacesAtOnce(Checks &checks) {
  auto target = checks.root + "/contended-target";
  std::barrier start(kThreads);
  std::barrier finish(kThreads, [&]() noexcept {
    std::array<char, 16> held = {};
    auto descriptor = open(target.c_str(), O_RDONLY);
    auto length = (descriptor < 0) ? -1 : read(descriptor, held.data(), held.size());
    close(descriptor);
    checks.check((length == 2) && (held[0] == held[1]),
                 "a file replaced by several at once is not one of theirs");
    checks.check(!unlink(target.c_str()), "removing a replaced file failed", errno);
  });

  unlink(target.c_str());
  together([&](size_t thread) {
    auto own = target + "." + std::to_string(thread);
    std::string text(2, static_cast<char>('a' + thread));
    for (int round = 0; round < kRounds; ++round) {
      auto descriptor = open(own.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
      checks.check(write(descriptor, text.data(), text.size()) == 2, "writing a file failed",
                   errno);
      close(descriptor);
      start.arrive_and_wait();
      checks.check(!rename(own.c_str(), target.c_str()),
                   "renaming to a name others rename to failed", errno);
      finish.arrive_and_wait();
    }
  });
}
} // namespace

int contendsForNames(const std::string &root) {
  Checks checks{root};
  locksWithFile(checks);
  makesOnce(checks);
  replacesAtOnce(checks);
  return checks.failures;
}
} // namespace desktop::contended_test

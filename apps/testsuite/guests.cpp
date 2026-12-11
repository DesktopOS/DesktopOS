/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guests
 *   Desktop Test Suite
 **********************************************************/
#include <base/log.h>
#include <signal.h>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// Virtual machines, which GuestTest (apps/guesttest) runs: this starts it and waits for it.
namespace desktop {
int testGuests();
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
} // namespace

int testGuests() { return runGuestTest({}, 60); }

// Guests of random code (fuzzing.md#guests).
int fuzzGuests(const std::string &seed, const std::string &guests) {
  return runGuestTest({"random", "--seed", seed, "--guests", guests},
                      60 + 5 * static_cast<int>(std::stoul(guests)));
}
} // namespace desktop

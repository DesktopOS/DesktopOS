/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   shutdown
 *   Desktop Power Utilities
 **********************************************************/
#include <base/power.h>
#include <base/process.h>
#include <base/system/systemcall.h>
#include <cstdio>
#include <string>
#include <string_view>

// Shuts down, restarts or suspends the machine.
//
// The power service does the work; this handles arguments and messages. A shutdown or restart
// returns only on failure, so the code after it is the failure path; a suspend returns once the
// machine is awake. See services/power.md.
namespace {
enum class Action { kShutDown, kRestart, kSleep };

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: shutdown [-r|--reboot] [-h|--halt] [-s|--sleep [-f|--force]] [reason...]\n");
  fprintf(out, "  Ends every program, flushes every volume, and shuts down the machine.\n");
  fprintf(out, "  -r, --reboot  restart instead of shutting down\n");
  fprintf(out, "  -h, --halt    shut down (the default)\n");
  fprintf(out, "  -s, --sleep   suspend to memory instead, until the power button is pressed or\n");
  fprintf(out, "                the lid opened, and return once awake; programs keep running\n");
  fprintf(out, "  -f, --force   with --sleep, suspend even if a device's driver cannot bring it\n");
  fprintf(out, "                back; that device may not work afterwards\n");
  return status;
}

int sleepMachine(const std::string &reason, bool force) {
  printf("Suspending...\n");
  fflush(stdout);

  long error = 0;
  desktop::power::Woken woken;
  if (desktop::power::suspend(reason.c_str(), error, force, &woken)) {
    printf("Awake.\n");
    if (woken.failed) {
      fprintf(stderr, "shutdown: %u device(s) did not come back; the log says which.\n",
              woken.failed);
      return 1;
    }
    return 0;
  }

  if (error == static_cast<long>(desktop::SystemCallError::kNoCall)) {
    fprintf(stderr, "shutdown: this machine cannot suspend; the log says why.\n");
  } else if (error == static_cast<long>(desktop::SystemCallError::kNotReady)) {
    fprintf(stderr, "shutdown: the machine is already stopping or suspending.\n");
  } else {
    fprintf(stderr, "shutdown: suspending failed (%ld).\n", error);
  }
  return 1;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto action = Action::kShutDown;
  auto force = false;
  std::string reason;

  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];

    // Options first, then the reason; no option is accepted after the reason starts, since the
    // reason is free text and a word that looks like an option is part of it. The last of -r, -h
    // and -s wins.
    if (reason.empty() && ((argument == "-r") || (argument == "--reboot"))) {
      action = Action::kRestart;
    } else if (reason.empty() && ((argument == "-h") || (argument == "--halt"))) {
      action = Action::kShutDown;
    } else if (reason.empty() && ((argument == "-s") || (argument == "--sleep"))) {
      action = Action::kSleep;
    } else if (reason.empty() && ((argument == "-f") || (argument == "--force"))) {
      force = true;
    } else if (reason.empty() && (argument == "--help")) {
      return usage(0);
    } else {
      if (!reason.empty()) {
        reason += ' ';
      }
      reason += argv[index];
    }
  }

  if (force && (action != Action::kSleep)) {
    fprintf(stderr, "shutdown: --force only applies to --sleep.\n");
    return usage(1);
  }

  if (action == Action::kSleep) {
    return sleepMachine(reason.empty() ? "shutdown -s" : reason, force);
  }

  auto restarting = action == Action::kRestart;
  printf("%s...\n", restarting ? "Restarting" : "Shutting down");
  fflush(stdout);

  // No writes remain in this utility. Power can end it after accepting the request rather than
  // waiting for an RPC reply that success never sends.
  long error = 0;
  if (restarting) {
    desktop::power::restart(reason.c_str(), error, true);
  } else {
    desktop::power::shutdown(reason.c_str(), error, true);
  }

  // Reached only on failure.
  fprintf(stderr, "shutdown: %s failed (%ld).\n", restarting ? "restart" : "shutdown", error);
  return 1;
}

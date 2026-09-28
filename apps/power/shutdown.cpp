/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   shutdown
 *   Desktop Power Utilities
 **********************************************************/
#include <base/power.h>
#include <base/process.h>
#include <cstdio>
#include <string>
#include <string_view>

// Shuts down or restarts the machine.
//
// The power service does the work; this handles arguments and messages. The call returns only on
// failure, so the code after it is the failure path. See services/power.md.
namespace {
int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: shutdown [-r|--reboot] [-h|--halt] [reason...]\n");
  fprintf(out, "  Ends every program, flushes every volume, and shuts down the machine.\n");
  fprintf(out, "  -r, --reboot  restart instead of shutting down\n");
  fprintf(out, "  -h, --halt    shut down (the default)\n");
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto restarting = false;
  std::string reason;

  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];

    // Options first, then the reason; no option is accepted after the reason starts, since the
    // reason is free text and a word that looks like an option is part of it.
    if (reason.empty() && ((argument == "-r") || (argument == "--reboot"))) {
      restarting = true;
    } else if (reason.empty() && ((argument == "-h") || (argument == "--halt"))) {
      restarting = false;
    } else if (reason.empty() && (argument == "--help")) {
      return usage(0);
    } else {
      if (!reason.empty()) {
        reason += ' ';
      }
      reason += argv[index];
    }
  }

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

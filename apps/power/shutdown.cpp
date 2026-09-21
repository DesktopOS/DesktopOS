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

// Stops the machine, or restarts it.
//
// Everything this does is the power service's; what is here is the argument and the message. The
// call does not come back when it worked, so the code after it is the failure path and nothing
// else. See services/power.md.
namespace {
int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: shutdown [-r|--reboot] [-h|--halt] [reason...]\n");
  fprintf(out, "  Ends every program, puts every volume onto its device, and stops the machine.\n");
  fprintf(out, "  -r, --reboot  restart instead of stopping\n");
  fprintf(out, "  -h, --halt    stop, which is what happens with no option at all\n");
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto restarting = false;
  std::string reason;

  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];

    // Options first and the reason after them, with no option accepted once the reason has begun:
    // a reason is free text and a word in it that looks like an option is a word in it.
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

  printf("%s the machine...\n", restarting ? "Restarting" : "Stopping");
  fflush(stdout);

  long error = 0;
  if (restarting) {
    desktop::power::restart(reason.c_str(), error);
  } else {
    desktop::power::shutdown(reason.c_str(), error);
  }

  // Only ever reached when it did not work.
  fprintf(stderr, "shutdown: the machine will not %s (%ld).\n", restarting ? "restart" : "stop",
          error);
  return 1;
}

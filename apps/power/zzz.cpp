/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   zzz
 *   Desktop Power Utilities
 **********************************************************/
#include <base/power.h>
#include <base/process.h>
#include <base/system/systemcall.h>
#include <cstdio>
#include <string>
#include <string_view>

// Suspends the machine to RAM, and returns once it has woken.
//
// Named as on the BSDs: `suspend` is a shell builtin in zsh and bash, which would shadow a program
// of that name. The power service does the work; see services/power.md.
namespace {
int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: zzz [-f|--force] [reason...]\n");
  fprintf(out, "  Suspends the machine to memory until the power button is pressed or the lid\n");
  fprintf(out, "  opened, and returns once it is awake.\n");
  fprintf(out, "  -f, --force  suspend even if a device's driver cannot bring it back; that\n");
  fprintf(out, "               device may not work afterwards\n");
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto force = false;
  std::string reason;

  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];

    // Options first, then the reason, as for shutdown.
    if (reason.empty() && ((argument == "-f") || (argument == "--force"))) {
      force = true;
    } else if (reason.empty() && ((argument == "-h") || (argument == "--help"))) {
      return usage(0);
    } else {
      if (!reason.empty()) {
        reason += ' ';
      }
      reason += argv[index];
    }
  }

  if (reason.empty()) {
    reason = "zzz";
  }

  printf("Suspending...\n");
  fflush(stdout);

  long error = 0;
  if (desktop::power::suspend(reason.c_str(), error, force)) {
    printf("Awake.\n");
    return 0;
  }

  if (error == static_cast<long>(desktop::SystemCallError::kNoCall)) {
    fprintf(stderr, "zzz: this machine cannot suspend; the log says why.\n");
  } else if (error == static_cast<long>(desktop::SystemCallError::kNotReady)) {
    fprintf(stderr, "zzz: the machine is already stopping or suspending.\n");
  } else {
    fprintf(stderr, "zzz: suspending failed (%ld).\n", error);
  }
  return 1;
}

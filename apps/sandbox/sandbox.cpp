/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   sandbox
 *   Desktop Core Program
 **********************************************************/
#include <base/process.h>
#include <base/spawn.h>
#include <cstdio>
#include <cstring>
#include <settings/sandbox.h>
#include <string>
#include <sys/wait.h>
#include <vector>

// Runs a command under a sandbox profile, and exits with its status:
//
//   sandbox <profile> [--] <command> [arguments...]
//
// The command and everything it starts have what the profile gives, never more than this program
// has, so a program can confine itself as well as be confined. With no arguments it lists the
// profiles. See library/loader.md#sandbox-profiles.
namespace {

namespace sandbox = desktop::settings::sandbox;

int list() {
  std::fprintf(stderr, "usage: sandbox <profile> [--] <command> [arguments...]\n");
  desktop::settings::Diagnostic diagnostic;
  auto store =
      desktop::settings::domain::open(desktop::settings::Roots{}, sandbox::kDomain, diagnostic);
  const auto *profiles = store ? store->get("profiles") : nullptr;
  if (profiles && profiles->isObject()) {
    std::fprintf(stderr, "profiles:\n");
    for (const auto &[name, value] : profiles->asObject()) {
      std::fprintf(stderr, "  %s\n", name.c_str());
    }
  }
  return 2;
}
} // namespace

int main(int argc, char *argv[], char *envp[]) {
  if (argc < 3) {
    return list();
  }

  sandbox::Profile profile;
  std::string error;
  if (!sandbox::read(argv[1], profile, error)) {
    std::fprintf(stderr, "sandbox: %s\n", error.c_str());
    return 2;
  }

  int first = (std::strcmp(argv[2], "--") == 0) ? 3 : 2;
  if (first >= argc) {
    return list();
  }

  std::vector<const char *> uses;
  for (const auto &entry : profile.uses) {
    uses.push_back(entry.c_str());
  }
  std::vector<desktop::base::SpawnFileGrant> files;
  for (const auto &[path, write] : profile.files) {
    files.push_back({path.c_str(), write});
  }
  desktop::base::SpawnRestriction restriction;
  restriction.uses = uses.data();
  restriction.useCount = uses.size();
  restriction.jit = profile.jit;
  restriction.view = profile.view;
  restriction.files = files.data();
  restriction.fileCount = files.size();
  restriction.temporary = profile.temporary.empty() ? nullptr : profile.temporary.c_str();
  restriction.bounds = true;

  size_t environmentCount = 0;
  while (envp && envp[environmentCount]) {
    ++environmentCount;
  }

  desktop::base::SpawnRequest request;
  request.name = argv[first];
  request.arguments = argv + first;
  request.argumentCount = static_cast<size_t>(argc - first);
  request.environment = envp;
  request.environmentCount = environmentCount;
  request.restriction = profile.full ? nullptr : &restriction;

  uint64_t child = 0;
  if (auto failed = desktop::base::spawn(request, &child)) {
    std::fprintf(stderr, "sandbox: %s could not be started under %s: %s\n", argv[first],
                 profile.name.c_str(), std::strerror(failed));
    return 127;
  }

  uint64_t ended = 0;
  int status = 0;
  if (desktop::base::waitFor(child, true, &ended, &status)) {
    return 1;
  }
  // A program a signal ended reports 128 plus the signal, as a shell does.
  return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
}

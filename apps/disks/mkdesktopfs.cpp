/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   mkdesktopfs
 *   Desktop System Utilities
 **********************************************************/
#include "../../library/setup/format.h"
#include "../../services/lock/slots.h"
#include "console.h"

#include <algorithm>
#include <base/async.h>
#include <base/executor.h>
#include <base/process.h>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <unistd.h>

// Formats a partition as an empty desktopfs volume, through the setup library
// (library/setup/format.h). See services/storage.md#formatting-a-partition.
//
// --encrypt encrypts it under a new key, which a password read from standard input and a recovery
// key it prints both unlock, and then unlocks it. See services/encryption-proposal.md.
namespace {

namespace setup = desktop::setup;

constexpr const char *kProgram = "mkdesktopfs";

struct Options {
  bool list = false;
  bool force = false;
  bool dryRun = false;
  bool encrypt = false;
  std::string uuid;
  std::string partition;
  setup::NewVolume volume;
};

desktop::base::Async<bool> listPartitions(setup::Services &services, const setup::Survey &survey) {
  // What an unmounted partition holds, which only reading it says.
  std::map<std::string, std::string> held;
  for (const auto &partition : survey.partitions) {
    if (!partition.mount) {
      held[partition.name] = co_await setup::recognize(services, partition);
    }
  }

  desktop::disks::printPartitions(survey, [&](const setup::Partition &partition) {
    auto found = held.find(partition.name);
    return ((found != held.end()) && !found->second.empty()) ? " [" + found->second + "]"
                                                             : std::string();
  });
  co_return true;
}

// Reads the password an encrypted volume is made under, twice at a terminal.
bool readPassword(std::string &into) {
  if (!desktop::lock::readSecret("Password: ", into) || into.empty()) {
    fprintf(stderr,
            "%s: a volume is encrypted under a password, and none was given; nothing was "
            "written.\n",
            kProgram);
    return false;
  }
  if (!isatty(STDIN_FILENO)) {
    return true;
  }

  std::string again;
  auto same = desktop::lock::readSecret("The same password again: ", again) && (again == into);
  std::fill(again.begin(), again.end(), '\0');
  if (!same) {
    fprintf(stderr, "%s: the two passwords differ; nothing was written.\n", kProgram);
  }
  return same;
}

desktop::base::Async<bool> format(desktop::base::Executor &executor, Options &options) {
  desktop::disks::Console console(kProgram);
  setup::Services services(executor, console);
  setup::Survey survey;
  if (!co_await services.connect() || !co_await setup::survey(services, survey)) {
    co_return false;
  }
  if (options.list) {
    co_return co_await listPartitions(services, survey);
  }

  const auto *partition = setup::find(survey, options.partition);
  if (!partition) {
    fprintf(stderr, "%s: no partition is %s; --list shows them.\n", kProgram,
            options.partition.c_str());
    co_return false;
  }
  auto &volume = options.volume;
  if (options.uuid.empty() ? !setup::randomUuid(volume.uuid)
                           : !setup::parseUuid(options.uuid, volume.uuid)) {
    fprintf(stderr, "%s: %s is not a UUID.\n", kProgram, options.uuid.c_str());
    co_return false;
  }
  if (!setup::canFormat(survey, *partition, volume, console)) {
    co_return false;
  }

  const auto &name = partition->name;
  auto recognized =
      partition->mount ? std::string() : co_await setup::recognize(services, *partition);
  auto held = setup::joined(setup::holdings(survey, *partition, recognized));
  if (!held.empty() && !options.force) {
    fprintf(stderr, "%s: %s %s. --force formats it anyway.\n", kProgram, name.c_str(),
            held.c_str());
    co_return false;
  }

  printf("Formatting %s, %s on %s (%s)%s%s:\n", name.c_str(),
         setup::sizeText(partition->bytes()).c_str(), partition->disk.c_str(),
         setup::mediumName(partition->medium), partition->gpt ? ", GPT partition " : "",
         partition->gpt ? partition->uniqueGuid.c_str() : "");
  printf("  desktopfs, labeled \"%s\", identity %s%s%s\n", volume.label.c_str(),
         setup::identity(volume.uuid).c_str(), options.encrypt ? ", encrypted" : "",
         volume.user ? ", a user volume" : "");
  if (!held.empty()) {
    printf("  replacing what it holds: it %s\n", held.c_str());
  }
  fflush(stdout);

  if (options.dryRun) {
    printf("Nothing was written (--dry-run).\n");
    co_return true;
  }
  if (options.encrypt && !readPassword(volume.password)) {
    co_return false;
  }

  setup::Formatted formatted;
  auto made = co_await setup::format(services, *partition, volume, formatted);
  std::fill(volume.password.begin(), volume.password.end(), '\0');
  if (!formatted.recovery.empty()) {
    printf("Its recovery key, which unlocks it if the password is lost, is\n  %s\n",
           formatted.recovery.c_str());
  }
  if (made) {
    printf("Formatted, and mounted at %s.\n", formatted.target.c_str());
  }
  co_return made;
}

desktop::base::Task run(desktop::base::Executor &executor, Options &options, int &result) {
  result = co_await format(executor, options) ? 0 : 1;
  executor.stop();
}

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out,
          "usage: mkdesktopfs --list\n"
          "       mkdesktopfs [--label LABEL] [--uuid UUID] [--user] [--encrypt] [--force]\n"
          "                   [--dry-run] PARTITION\n"
          "Formats a partition as an empty desktopfs volume, which is then mounted under\n"
          "/Volumes. PARTITION is a name --list shows, such as volume/2, a GPT partition's\n"
          "unique GUID, or the mount point of the volume it holds.\n"
          "  --list         show every partition and what it holds, and write nothing\n"
          "  --label LABEL  the volume's label, which names its mount point: at most %zu\n"
          "                 bytes of UTF-8 (default: none, which is mounted as Untitled)\n"
          "  --uuid UUID    the volume's identity, which user= names (default: a new one)\n"
          "  --user         mark it as a user volume, which /User may link to without user=\n"
          "                 naming it\n"
          "  --encrypt      encrypt it under a password read from standard input, and print\n"
          "                 a recovery key that also unlocks it\n"
          "  --force        format a partition that holds a volume or another system's\n"
          "                 file system, or is an EFI system partition\n"
          "  --dry-run      say what would be formatted, and write nothing\n",
          setup::kDesktopLabelSize);
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  Options options;
  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];
    if (argument == "--list") {
      options.list = true;
    } else if (argument == "--force") {
      options.force = true;
    } else if (argument == "--dry-run") {
      options.dryRun = true;
    } else if (argument == "--encrypt") {
      options.encrypt = true;
    } else if (argument == "--user") {
      options.volume.user = true;
    } else if ((argument == "--label") && (index + 1 < argc)) {
      options.volume.label = argv[++index];
    } else if ((argument == "--uuid") && (index + 1 < argc)) {
      options.uuid = argv[++index];
    } else if ((argument == "-h") || (argument == "--help")) {
      return usage(0);
    } else if (!argument.starts_with("-") && options.partition.empty()) {
      options.partition = argument;
    } else {
      fprintf(stderr, "%s: %s is not an option.\n", kProgram, argv[index]);
      return usage(1);
    }
  }

  if (options.list == !options.partition.empty()) {
    fprintf(stderr, "%s: name one partition to format, or --list them.\n", kProgram);
    return usage(1);
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "%s: could not create an executor.\n", kProgram);
    return 1;
  }

  int result = 1;
  executor.spawn(run(executor, options, result));
  executor.run();
  return result;
}

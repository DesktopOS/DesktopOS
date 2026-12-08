/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Formatting a partition as a FAT volume
 *   Desktop Core Program
 **********************************************************/
#include "console.h"
#include "formatting.h"

#include <base/async.h>
#include <base/executor.h>
#include <cstdio>
#include <string_view>

// Formats a partition as an empty FAT32 volume, through the setup library
// (library/setup/format.h). See services/storage.md#formatting-a-partition.
namespace {

namespace setup = desktop::setup;

constexpr const char *kProgram = "mkfat";

desktop::base::Async<bool> format(desktop::base::Executor &executor,
                                  desktop::disks::Formatting &options) {
  desktop::disks::Console console(kProgram);
  setup::Services services(executor, console);
  setup::Survey survey;
  co_return co_await services.connect() && co_await setup::survey(services, survey) &&
      co_await desktop::disks::format(services, survey, options);
}

desktop::base::Task run(desktop::base::Executor &executor, desktop::disks::Formatting &options,
                        int &result) {
  result = co_await format(executor, options) ? 0 : 1;
  executor.stop();
}

int usage(int status) {
  fprintf(status ? stderr : stdout,
          "usage: mkfat [--label LABEL] [--force] [--dry-run] PARTITION\n"
          "Formats a partition as an empty FAT32 volume, which other systems read and firmware\n"
          "starts from, and which is then mounted under /Volumes. PARTITION is a name \"partition\n"
          "list\" shows, such as volume/2, a GPT partition's unique GUID, or the mount point of\n"
          "the volume it holds.\n"
          "  --label LABEL  the volume's label, which names its mount point: at most %zu letters,\n"
          "                 digits, spaces and the like, kept in upper case (default: none, which\n"
          "                 is mounted as Untitled)\n"
          "  --force        format a partition that holds a volume or another system's file\n"
          "                 system, or is an EFI system partition\n"
          "  --dry-run      say what would be formatted, and write nothing\n"
          "It is run from the launcher's Run row.\n",
          setup::kFatLabelSize);
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  desktop::disks::Formatting options;
  options.program = kProgram;
  options.volume.kind = setup::Kind::kFat;
  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];
    if (argument == "--force") {
      options.force = true;
    } else if (argument == "--dry-run") {
      options.dryRun = true;
    } else if ((argument == "--label") && (index + 1 < argc)) {
      options.volume.label = argv[++index];
    } else if ((argument == "-h") || (argument == "--help")) {
      return usage(0);
    } else if (!argument.starts_with("-") && options.partition.empty()) {
      options.partition = argument;
    } else {
      fprintf(stderr, "%s: %s is not an option.\n", kProgram, argv[index]);
      return usage(1);
    }
  }
  if (options.partition.empty()) {
    return usage(1);
  }

  desktop::base::Executor executor;
  if (!executor.valid() || !setup::randomUuid(options.volume.uuid)) {
    fprintf(stderr, "%s: could not create an executor or a volume identity.\n", kProgram);
    return 1;
  }
  int result = 1;
  executor.spawn(run(executor, options, result));
  executor.run();
  return result;
}

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Formatting a partition from a command line
 *   Desktop Core Program
 **********************************************************/
#include "formatting.h"

#include <algorithm>
#include <cstdio>

namespace desktop::disks {

base::Async<bool> format(setup::Services &services, const setup::Survey &survey,
                         Formatting &options) {
  const auto *partition = setup::find(survey, options.partition);
  if (!partition) {
    fprintf(stderr, "%s: no partition is %s; \"partition list\" shows them.\n", options.program,
            options.partition.c_str());
    co_return false;
  }
  auto &volume = options.volume;
  if (!setup::canFormat(survey, *partition, volume, services.report())) {
    co_return false;
  }

  const auto &name = partition->name;
  auto recognized =
      partition->mount ? std::string() : co_await setup::recognize(services, *partition);
  auto held = setup::joined(setup::holdings(survey, *partition, recognized));
  if (!held.empty() && !options.force) {
    fprintf(stderr, "%s: %s %s. --force formats it anyway.\n", options.program, name.c_str(),
            held.c_str());
    co_return false;
  }

  printf("Formatting %s, %s on %s (%s)%s%s:\n", name.c_str(),
         setup::sizeText(partition->bytes()).c_str(), partition->disk.c_str(),
         setup::mediumName(partition->medium), partition->gpt ? ", GPT partition " : "",
         partition->gpt ? partition->uniqueGuid.c_str() : "");
  printf("  %s, labeled \"%s\", identity %s%s%s\n",
         (volume.kind == setup::Kind::kFat) ? "FAT32" : "desktopfs",
         setup::keptLabel(volume.kind, volume.label).c_str(), setup::identity(volume).c_str(),
         options.password ? ", encrypted" : "", volume.user ? ", a user volume" : "");
  if (!held.empty()) {
    printf("  replacing what it holds: it %s\n", held.c_str());
  }
  fflush(stdout);

  if (options.dryRun) {
    printf("Nothing was written (--dry-run).\n");
    co_return true;
  }
  if (options.password && !options.password(volume.password)) {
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
} // namespace desktop::disks

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the disk utilities print
 *   Desktop System Utilities
 **********************************************************/
#include "console.h"

#include <cstdio>

namespace desktop::disks {
namespace {

// A file smaller than this is fetched too quickly to say how far it has got.
constexpr uint64_t kWorthSaying = 4 * 1024 * 1024;
} // namespace

void Console::problem(setup::Problem kind, const std::string &text) {
  fprintf(stderr, "%s: %s%s.\n", program_, text.c_str(), advice_ ? advice_(kind).c_str() : "");
}

void Console::step(const std::string &text) {
  printf("  %s.\n", text.c_str());
  fflush(stdout);
}

void Console::progress(setup::Stage stage, const std::string &name, uint64_t done, uint64_t total) {
  if ((stage != stage_) || (name != name_)) {
    stage_ = stage;
    name_ = name;
    reported_ = 0;
  }
  if ((stage == setup::Stage::kChecking) || (total < kWorthSaying)) {
    return;
  }

  auto percent = static_cast<unsigned>(done * 100 / total);
  if (percent >= reported_ + 10) {
    reported_ = percent - percent % 10;
    if (stage == setup::Stage::kFetching) {
      printf("  %s: fetched %u%%\n", name.c_str(), reported_);
    } else {
      printf("  written %u%%\n", reported_);
    }
    fflush(stdout);
  }
}

void printPartitions(const setup::Survey &survey,
                     const std::function<std::string(const setup::Partition &)> &roles) {
  printf("%-10s %-8s %-9s %9s  %-18s %-36s  %s\n", "PARTITION", "DISK", "MEDIUM", "SIZE",
         "GPT NAME", "UNIQUE GUID", "CONTENTS");
  for (const auto &partition : survey.partitions) {
    std::string contents = "-";
    if (partition.mount) {
      contents = partition.mount->format + " \"" + partition.mount->label + "\" at " +
                 partition.mount->target;
      if (!partition.mount->seal.empty()) {
        contents += ", sealed " + partition.mount->seal.substr(0, 12);
      }
    }
    std::string notes;
    if (survey.system && (partition.name == survey.system->source)) {
      notes += " [running system]";
    }
    if (survey.user && (partition.name == survey.user->source)) {
      notes += " [/User]";
    }
    if (partition.mount && partition.mount->userVolume) {
      notes += " [user volume]";
    }
    if (partition.gpt && (partition.typeGuid == setup::kEspType)) {
      notes += " [EFI system]";
    }
    if (roles) {
      notes += roles(partition);
    }
    printf("%-10s %-8s %-9s %9s  %-18s %-36s  %s%s\n", partition.name.c_str(),
           partition.disk.c_str(), setup::mediumName(partition.medium),
           setup::sizeText(partition.bytes()).c_str(),
           partition.label.empty() ? "-" : partition.label.c_str(),
           partition.uniqueGuid.empty() ? "-" : partition.uniqueGuid.c_str(), contents.c_str(),
           notes.c_str());
  }
}
} // namespace desktop::disks

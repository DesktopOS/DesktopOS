/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   partition
 *   Desktop System Utilities
 **********************************************************/
#include "../../library/setup/partition.h"
#include "../../library/setup/format.h"
#include "../../library/setup/prepare.h"
#include "console.h"

#include <base/async.h>
#include <base/executor.h>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Lists disks, makes, deletes, renames and lengthens the partitions on them, and labels the volumes
// in those, through the setup library (library/setup/partition.h). See
// services/storage.md#partitioning-a-disk.
namespace {

namespace setup = desktop::setup;

constexpr const char *kProgram = "partition";

// What the user volume `prepare` makes is labeled without --user, which makes the user name user
// (services/storage.md#the-user-name).
constexpr const char *kUserLabel = "User";

struct Options {
  std::string command;
  std::string subject;
  std::string name;
  std::string user = kUserLabel;
  std::string type = "desktop";
  uint64_t bytes = 0;
  bool force = false;
};

int usage(int status) {
  fprintf(status ? stderr : stdout,
          "usage: partition list\n"
          "       partition table DISK [--force]\n"
          "       partition prepare DISK [--user NAME]\n"
          "       partition create DISK [--size SIZE] [--type TYPE] [--name NAME]\n"
          "       partition delete PARTITION [--force]\n"
          "       partition rename PARTITION NAME\n"
          "       partition label PARTITION LABEL\n"
          "       partition grow PARTITION [--size SIZE]\n"
          "DISK is a name \"partition list\" shows, such as block/0. PARTITION is a name such\n"
          "as volume/2, a partition's unique GUID, or the mount point of the volume it holds.\n"
          "  list     show each disk's partitions and free space\n"
          "  table    write a new, empty GUID partition table\n"
          "  prepare  create what an install needs and the disk lacks, in its free space: an\n"
          "           EFI system partition, two system partitions, and a user volume in the\n"
          "           rest\n"
          "  create   create an empty partition in the first free space that fits\n"
          "  delete   delete a partition and what it holds\n"
          "  rename   change a partition's name in the table\n"
          "  label    change the label of a partition's volume; \"\" removes it. The mount\n"
          "           point follows the label the next time the volume is mounted.\n"
          "  grow     extend a partition into the free space after it. A desktopfs volume\n"
          "           grows to fill it the next time it is mounted.\n"
          "  --size SIZE  the size, such as 512M or 100G (default: as large as possible)\n"
          "  --type TYPE  desktop (a desktopfs volume, the default), system (an installed\n"
          "               system, named \"%s\"), fat, efi, or a type GUID\n"
          "  --name NAME  the partition's name in the table, at most 36 characters\n"
          "  --user NAME  the user name, and the label of the user volume prepare creates\n"
          "               (default: %s)\n"
          "  --force      delete what holds a volume or another system's files\n"
          "Run it from the launcher's Run row.\n",
          setup::kSlotName, kUserLabel);
  return status;
}

const char *schemeName(::Scheme scheme) {
  switch (scheme) {
  case ::Scheme::GPT:
    return "GUID partition table";
  case ::Scheme::MBR:
    return "master boot record";
  case ::Scheme::NONE:
    return "no partition table";
  default:
    return "an unsupported partition table";
  }
}

desktop::base::Async<bool> list(setup::Services &services, const setup::Survey &survey) {
  for (const auto &disk : survey.disks) {
    auto whole = (disk.scheme == ::Scheme::UNKNOWN)
                     ? std::string()
                     : co_await setup::holding(services, survey, disk);
    printf("%s  %s  %s%s%s, %s%s%s%s\n", disk.name.c_str(), setup::sizeText(disk.bytes()).c_str(),
           setup::mediumName(disk.medium), disk.model.empty() ? "" : " ", disk.model.c_str(),
           schemeName(disk.scheme), disk.readOnly ? ", read only" : "", whole.empty() ? "" : "; ",
           whole.c_str());

    // The partitions and the free space between them, in the order of their blocks.
    auto spaces = setup::freeSpace(survey, disk);
    size_t next = 0;
    auto showSpaces = [&](uint64_t until) {
      for (; (next < spaces.size()) && (spaces[next].first < until); ++next) {
        printf("  %-10s %9s\n", "free",
               setup::sizeText(spaces[next].count * disk.blockSize).c_str());
      }
    };
    for (const auto *partition : setup::partitionsOf(survey, disk)) {
      showSpaces(partition->firstBlock);
      auto type = setup::typeName(partition->typeGuid);
      if (!partition->gpt) {
        char number[16];
        snprintf(number, sizeof(number), "MBR type %02x", partition->mbrType);
        type = number;
      }
      std::string holds;
      if (partition->mount) {
        holds = partition->mount->format + " \"" + partition->mount->label + "\"" +
                partition->mount->where();
      } else {
        holds = co_await setup::recognize(services, *partition);
      }
      printf("  %-10s %9s  %-18s %-18s %-36s  %s\n", partition->name.c_str(),
             setup::sizeText(partition->bytes()).c_str(),
             type.empty() ? partition->typeGuid.substr(0, 8).c_str() : type.c_str(),
             partition->label.empty() ? "-" : partition->label.c_str(),
             partition->uniqueGuid.empty() ? "-" : partition->uniqueGuid.c_str(),
             holds.empty() ? "-" : holds.c_str());
    }
    showSpaces(UINT64_MAX);
  }
  co_return true;
}

// Whether partitions may be deleted: what they hold is said, and needs --force.
desktop::base::Async<bool> mayGo(setup::Services &services, const setup::Survey &survey,
                                 std::vector<const setup::Partition *> partitions, bool force) {
  auto okay = true;
  for (const auto *partition : partitions) {
    okay = setup::canDelete(survey, *partition, services.report()) && okay;
  }
  if (!okay) {
    co_return false;
  }
  for (const auto *partition : partitions) {
    auto recognized =
        partition->mount ? std::string() : co_await setup::recognize(services, *partition);
    auto held = setup::joined(setup::holdings(survey, *partition, recognized));
    if (held.empty()) {
      continue;
    }
    if (force) {
      printf("Deleting %s, which %s.\n", partition->name.c_str(), held.c_str());
    } else {
      fprintf(stderr, "%s: %s %s. --force deletes it anyway.\n", kProgram, partition->name.c_str(),
              held.c_str());
      okay = false;
    }
  }
  fflush(stdout);
  co_return okay;
}

desktop::base::Async<bool> prepare(setup::Services &services, const setup::Survey &survey,
                                   const setup::Disk &disk, const std::string &name) {
  auto user = !setup::hasUserVolume(survey, disk);
  if (user && !setup::canName(name, services.report())) {
    co_return false;
  }
  setup::Preparation wanted;
  if (!setup::plan(survey, disk, false, user, wanted, services.report())) {
    co_return false;
  }
  if (wanted.empty()) {
    printf("%s has everything an install needs.\n", disk.name.c_str());
    co_return true;
  }
  setup::NewVolume volume;
  volume.label = name;
  volume.user = true;
  setup::Formatted made;
  if (!setup::randomUuid(volume.uuid)) {
    fprintf(stderr, "%s: could not generate an identity for the user volume.\n", kProgram);
    co_return false;
  }
  if (!co_await setup::prepare(services, survey, disk, wanted, volume, made)) {
    co_return false;
  }
  printf("%s is ready for an install.%s\n", disk.name.c_str(),
         made.target.empty() ? "" : (" The user volume is at " + made.target + ".").c_str());
  co_return true;
}

desktop::base::Async<bool> change(desktop::base::Executor &executor, const Options &options) {
  desktop::disks::Console console(kProgram, [&](setup::Problem kind) -> std::string {
    switch (kind) {
    case setup::Problem::kNoTable:
      return "; \"partition table\" writes one, deleting everything on the disk";
    case setup::Problem::kDenied:
      return "; run it from the launcher's Run row";
    default:
      return {};
    }
  });
  setup::Services services(executor, console);
  setup::Survey survey;
  if (!co_await services.connect() || !co_await setup::survey(services, survey)) {
    co_return false;
  }
  if (options.command == "list") {
    co_return co_await list(services, survey);
  }

  if ((options.command == "table") || (options.command == "create") ||
      (options.command == "prepare")) {
    const auto *disk = setup::findDisk(survey, options.subject);
    if (!disk) {
      fprintf(stderr, "%s: no disk is %s; \"partition list\" shows them.\n", kProgram,
              options.subject.c_str());
      co_return false;
    }
    if (options.command == "table") {
      auto held = co_await setup::holding(services, survey, *disk);
      if (!held.empty() && !options.force) {
        fprintf(stderr, "%s: %s %s. --force replaces it.\n", kProgram, disk->name.c_str(),
                held.c_str());
        co_return false;
      }
      if (!co_await mayGo(services, survey, setup::partitionsOf(survey, *disk), options.force) ||
          !co_await setup::createTable(services, survey, *disk)) {
        co_return false;
      }
      printf("%s has a new partition table.\n", disk->name.c_str());
      co_return true;
    }

    if (options.command == "prepare") {
      co_return co_await prepare(services, survey, *disk, options.user);
    }

    setup::NewPartition wanted{options.type, options.name, options.bytes};
    if (options.type == "desktop") {
      wanted.type = setup::typeOf(setup::Use::kDesktop);
    } else if (options.type == "system") {
      wanted.type = setup::typeOf(setup::Use::kDesktop);
      wanted.name = setup::kSlotName;
    } else if (options.type == "fat") {
      wanted.type = setup::typeOf(setup::Use::kFat);
    } else if (options.type == "efi") {
      wanted.type = setup::typeOf(setup::Use::kEfi);
    }
    std::string made;
    if (!co_await setup::createPartition(services, survey, *disk, wanted, made)) {
      co_return false;
    }
    printf("Made %s on %s.\n", made.c_str(), disk->name.c_str());
    co_return true;
  }

  const auto *partition = setup::find(survey, options.subject);
  if (!partition) {
    fprintf(stderr, "%s: no partition is %s; \"partition list\" shows them.\n", kProgram,
            options.subject.c_str());
    co_return false;
  }
  if (options.command == "delete") {
    std::vector<const setup::Partition *> going{partition};
    if (!co_await mayGo(services, survey, std::move(going), options.force) ||
        !co_await setup::deletePartition(services, survey, *partition)) {
      co_return false;
    }
    printf("Deleted %s.\n", partition->name.c_str());
  } else if (options.command == "rename") {
    if (!co_await setup::renamePartition(services, survey, *partition, options.name)) {
      co_return false;
    }
    printf("Renamed %s.\n", partition->name.c_str());
  } else if (options.command == "label") {
    std::string label;
    if (!co_await setup::relabel(services, *partition, options.name, label)) {
      co_return false;
    }
    printf("%s is labeled \"%s\". It stays mounted at %s until it is next mounted.\n",
           partition->name.c_str(), label.c_str(), partition->mount->target.c_str());
  } else {
    if (!co_await setup::growPartition(services, survey, *partition, options.bytes)) {
      co_return false;
    }
    printf("%s was extended. A desktopfs volume grows to fill it the next time it is mounted.\n",
           partition->name.c_str());
  }
  co_return true;
}

desktop::base::Task run(desktop::base::Executor &executor, const Options &options, int &result) {
  result = co_await change(executor, options) ? 0 : 1;
  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  Options options;
  std::vector<std::string> words;
  auto sized = false;
  auto typed = false;
  auto named = false;
  auto users = false;
  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];
    if ((argument == "-h") || (argument == "--help")) {
      return usage(0);
    }
    if (argument == "--force") {
      options.force = true;
    } else if ((argument == "--size") && (index + 1 < argc)) {
      if (!setup::parseSize(argv[++index], options.bytes)) {
        fprintf(stderr, "%s: %s is not a size such as 512M or 100G.\n", kProgram, argv[index]);
        return 1;
      }
      sized = true;
    } else if ((argument == "--type") && (index + 1 < argc)) {
      options.type = argv[++index];
      typed = true;
    } else if ((argument == "--name") && (index + 1 < argc)) {
      options.name = argv[++index];
      named = true;
    } else if ((argument == "--user") && (index + 1 < argc)) {
      options.user = argv[++index];
      users = true;
    } else if (argument.starts_with("--")) {
      fprintf(stderr, "%s: %s is not an option.\n", kProgram, argv[index]);
      return usage(1);
    } else {
      words.emplace_back(argument);
    }
  }

  // What each command takes after its name, and the options it has.
  struct Command {
    const char *name;
    size_t words;
    bool size;
    bool details;
    bool force;
  };
  static constexpr Command kCommands[] = {
      {"list", 0, false, false, false},   {"table", 1, false, false, true},
      {"create", 1, true, true, false},   {"delete", 1, false, false, true},
      {"rename", 2, false, false, false}, {"label", 2, false, false, false},
      {"grow", 1, true, false, false},    {"prepare", 1, false, false, false},
  };
  const Command *command = nullptr;
  for (const auto &candidate : kCommands) {
    if (!words.empty() && (words[0] == candidate.name)) {
      command = &candidate;
    }
  }
  if (!command || (words.size() != command->words + 1) || (sized && !command->size) ||
      ((typed || named) && !command->details) || (options.force && !command->force) ||
      (users && (words[0] != "prepare"))) {
    return usage(1);
  }
  options.command = words[0];
  options.subject = (words.size() > 1) ? words[1] : "";
  if (words.size() > 2) {
    options.name = words[2];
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

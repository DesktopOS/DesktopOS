/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   sysinstall
 *   Desktop System Utilities
 **********************************************************/
#include "../../library/setup/bootfiles.h"
#include "../../library/setup/build.h"
#include "../../library/setup/firmware.h"
#include "../../library/setup/install.h"
#include "../disks/console.h"

#include <base/async.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/power.h>
#include <base/process.h>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

// Copies a build onto a disk it can boot from, through the setup library
// (library/setup/install.h): the running build, whose boot files a network boot's boot partition
// holds, or one fetched from the manifest --from names, which tools/publish.py serves; see
// kernel/boot.md#installing-to-a-disk.
//
// An install beside another system ends by having the firmware start it, through
// library/setup/firmware.h, which --boot-entry does alone; see services/storage.md#boot-entries.
//
// --reboot restarts the machine through the Power service once an install has written everything
// and flushed the volumes; see services/power.md.
//
// The EFI system partition is read only to every program without vfs:boot, which this declares, so
// it is also how the command line beside the loader changes (--set-command-line), and where the
// source --update fetches from is kept, which nothing a person's programs can write. See
// services/files.md#boot-partitions.
namespace {

namespace setup = desktop::setup;

using setup::Problem;
using setup::shortSeal;
using setup::sizeText;

constexpr const char *kProgram = "sysinstall";

struct Options {
  bool list = false;
  bool dryRun = false;
  bool removable = false;
  bool force = false;
  bool update = false;
  bool reinstall = false;
  bool reboot = false;
  bool confirm = false;
  bool bootEntry = false;
  std::string slot;
  std::string esp;
  std::string from;
  std::optional<std::string> commandLine;
  std::optional<std::string> setCommandLine;

  // The volume --set-user-volume marks, or --clear-user-volume unmarks, and which.
  std::optional<std::string> markVolume;
  bool marking = false;
};

// What to do about a problem, in this program's options.
std::string advice(Problem problem) {
  switch (problem) {
  case Problem::kNoBootFiles:
    return ". A network boot of this build provides them at /Volumes/BOOT, and --from installs a "
           "build from elsewhere";
  case Problem::kNoSlot:
    return ", as \"partition prepare DISK\" does, or name a partition with --slot PARTUUID";
  case Problem::kSlotsApart:
    return "; choose one with --slot";
  case Problem::kNoEsp:
    return "; name one with --esp, or make one with \"partition prepare DISK\"";
  case Problem::kSeveralEsps:
    return "; choose one with --esp, by its unique GUID or where it is mounted";
  case Problem::kEspNotMounted:
    return "; \"mkfat --force\" formats it, if nothing in it is needed";
  case Problem::kUnconfirmed:
    return ". sysinstall --confirm ends the count, keeping the running build to fall back to";
  case Problem::kHolds:
    return ". --force overwrites it";
  case Problem::kDenied:
    return "; run it from the launcher's Run row";
  default:
    return {};
  }
}

// The partitions, the running build, and the directory of the loader that started this boot, if it
// came from a partition, with the command line beside it, which that build's next boot reads.
void printList(const setup::Survey &survey, const setup::RunningBuild &running) {
  desktop::disks::printPartitions(survey, [](const setup::Partition &partition) {
    return std::string(setup::isSlot(partition) ? " [slot]" : "");
  });
  printf("\nRunning build: DesktopOS %s, sealed %s, a %s system volume.\n",
         running.version().c_str(), shortSeal(running.seal()).c_str(),
         sizeText(running.systemBytes()).c_str());
  printf("Boot files: %s\n",
         running.directory().empty() ? "not found on any FAT volume" : running.directory().c_str());

  setup::Loader loader;
  desktop::SystemCallError error;
  if (!setup::findLoader(survey, loader, error) || loader.directory.empty()) {
    return;
  }
  if (loader.hasCommandLine) {
    printf("Started from: %s, whose next boot's command line is \"%s\"\n", loader.directory.c_str(),
           loader.commandLine.c_str());
  } else {
    printf("Started from: %s, which holds no command line\n", loader.directory.c_str());
  }
}

bool confirmBoot(const setup::Survey &survey, setup::Report &report) {
  std::string directory;
  switch (setup::confirmBoot(survey, directory, report)) {
  case setup::Confirmed::kFailed:
    return false;
  case setup::Confirmed::kUncounted:
    printf("This boot was not counted, so there is nothing to confirm.\n");
    return true;
  case setup::Confirmed::kAlready:
    printf("There is no boot counter in %s, so this boot was confirmed already.\n",
           directory.c_str());
    return true;
  case setup::Confirmed::kConfirmed:
    printf("Confirmed: the build in %s reached the desktop, so its boots are no longer counted.\n",
           directory.c_str());
    return true;
  }
  return false;
}

bool setCommandLine(const setup::Survey &survey, const std::string &line, setup::Report &report) {
  setup::Loader before;
  if (!setup::setCommandLine(survey, line, before, report)) {
    return false;
  }
  if (before.hasCommandLine) {
    printf("The command line in %s was \"%s\".\n", before.directory.c_str(),
           before.commandLine.c_str());
  }
  printf("It is now \"%s\", from the next boot of the build in %s.\n", line.c_str(),
         before.directory.c_str());
  return true;
}

desktop::base::Async<bool> markUserVolume(setup::Services &services, const setup::Survey &survey,
                                          const std::string &named, bool marking) {
  const auto *partition = setup::find(survey, named);
  const auto *mount = partition ? partition->mount : nullptr;
  if (!mount || !mount->target.starts_with("/Volumes/")) {
    fprintf(stderr, "%s: %s is %s.\n", kProgram, named.c_str(),
            mount ? "the running system volume" : "no partition holding a mounted volume");
    co_return false;
  }
  if (!co_await setup::markUserVolume(services, *mount, marking)) {
    co_return false;
  }

  printf("%s is %s a user volume, from the next boot.\n", mount->target.c_str(),
         marking ? "now" : "no longer");
  for (const auto &other : survey.mounts) {
    if (marking && other.userVolume && (&other != mount)) {
      printf("%s is marked too.\n", other.target.c_str());
    }
  }
  if (auto user = desktop::base::commandLineOption("user")) {
    printf("This boot's command line names user=%s; while a boot's does, it reads no mark.\n",
           user->c_str());
  }
  co_return true;
}

// What the firmware starts, in the order it tries.
desktop::base::Async<bool> printEntries(setup::Services &services, const setup::Survey &survey) {
  std::vector<setup::BootEntry> entries;
  auto supported = false;
  if (!co_await setup::bootEntries(services, entries, supported)) {
    co_return false;
  }
  if (!supported) {
    co_return true;
  }

  printf("\nThe firmware starts, in order:\n");
  for (const auto &entry : entries) {
    const auto *partition =
        entry.partition.empty() ? nullptr : setup::find(survey, entry.partition);
    printf("  Boot%04X \"%s\"%s", entry.number, entry.description.c_str(),
           entry.active ? "" : ", which is off");
    if (!entry.path.empty()) {
      printf(": %s on %s", entry.path.c_str(),
             partition ? partition->name.c_str() : entry.partition.c_str());
    }
    printf("\n");
  }
  if (entries.empty()) {
    printf("  nothing it has an entry for\n");
  }
  co_return true;
}

// Has the firmware start the build installed on `esp`.
desktop::base::Async<bool> addEntry(setup::Services &services, const setup::Partition &esp) {
  auto added = false;
  if (!co_await setup::addBootEntry(services, esp, added)) {
    co_return false;
  }
  printf(added ? "The firmware now starts \"%s\" first: %s on %s.\n"
               : "The firmware already has an entry for \"%s\", which was left as it is: %s on "
                 "%s.\n",
         setup::kEntryName, setup::installedLoader().c_str(), esp.name.c_str());
  co_return true;
}

// What an install is about to write, and what it replaces.
void printPlan(const setup::Target &target, const setup::Build &build,
               const std::string &commandLine, bool removable) {
  const auto &slot = *target.slot;
  const auto &root = target.esp->mount->target;
  printf("Installing the build sealed %s from %s:\n", shortSeal(build.seal()).c_str(),
         build.location().c_str());
  printf("  system volume (%s) into %s, %s on %s, GUID %s%s\n",
         sizeText(build.systemBytes()).c_str(), slot.name.c_str(), sizeText(slot.bytes()).c_str(),
         slot.disk.c_str(), slot.uniqueGuid.c_str(),
         slot.mount ? (", replacing \"" + slot.mount->label + "\"").c_str() : "");
  printf("  boot files into %s/%s%s\n", root.c_str(), setup::kInstallDirectory,
         removable ? (" and " + root + "/" + setup::kRemovableDirectory).c_str() : "");
  printf("  command line: \"%s\"\n", commandLine.c_str());
  if (auto source = setup::recordedSource(target, build); !source.empty()) {
    printf("  updates from: %s\n", source.c_str());
  }

  const auto &installed = target.installed;
  if (!installed.seal.empty() && installed.counting) {
    printf("  replacing the installed build sealed %s, which has not reached the desktop%s\n",
           shortSeal(installed.seal).c_str(),
           installed.previousSeal.empty()
               ? ""
               : (", and keeping the previous one sealed " + shortSeal(installed.previousSeal))
                     .c_str());
  } else if (!installed.seal.empty()) {
    printf("  replacing the installed build sealed %s, and keeping it as the previous one\n",
           shortSeal(installed.seal).c_str());
  }
  if (target.lastCopy) {
    printf("  only one slot, which holds the installed build: the disk cannot boot until this "
           "install finishes\n");
  }
  fflush(stdout);
}

// Installs a build, setting `installed` once it has been written and flushed. True also when there
// was nothing to do.
desktop::base::Async<bool> install(setup::Services &services, const setup::Survey &survey,
                                   setup::RunningBuild &running, const Options &options,
                                   bool &installed) {
  auto &report = services.report();
  auto fetching = !options.from.empty() || options.update;
  if (!fetching && !co_await running.load()) {
    co_return false;
  }

  setup::Target target;
  if (!setup::chooseTarget(survey, {.slot = options.slot, .esp = options.esp},
                           running.systemBytes(), target, report)) {
    co_return false;
  }

  // The running build is written again only when asked to, since that would replace the build kept
  // to fall back to with a copy of it.
  if (!fetching && !options.reinstall && !options.commandLine &&
      setup::alreadyInstalled(survey, target, running)) {
    printf("The running build, sealed %s, is already installed; --reinstall installs it again.\n",
           shortSeal(running.seal()).c_str());
    co_return true;
  }

  // The build: a fetched one is named by its manifest first, and the rest is fetched once an
  // install is needed.
  setup::Build *build = &running;
  std::unique_ptr<setup::FetchedBuild> fetched;
  if (fetching) {
    const auto &root = target.esp->mount->target;
    auto source = options.update ? target.installed.source : options.from;
    if (source.empty()) {
      fprintf(stderr,
              "%s: %s/%s/%s does not say where the installed build was fetched from, so there is "
              "nothing to update from. Install once with --from SOURCE, which records it there.\n",
              kProgram, root.c_str(), setup::kInstallDirectory, setup::kSourceFile);
      co_return false;
    }

    fetched = std::make_unique<setup::FetchedBuild>(source, report);
    build = fetched.get();
    if (!co_await build->identify()) {
      co_return false;
    }
    if (!options.reinstall && setup::alreadyInstalled(survey, target, *build)) {
      printf("The build at %s, sealed %s, is already installed; --reinstall installs it again.\n",
             source.c_str(), shortSeal(build->seal()).c_str());
      co_return options.dryRun || (source == target.installed.source) ||
          setup::recordSource(root, source, report);
    }

    printf("Fetching the build sealed %s%s from %s:\n", shortSeal(build->seal()).c_str(),
           build->version().empty() ? "" : (", DesktopOS " + build->version()).c_str(),
           source.c_str());
    fflush(stdout);
    if (!co_await build->load()) {
      fprintf(stderr, "%s: nothing was written.\n", kProgram);
      co_return false;
    }
  }

  auto commandLine =
      options.commandLine ? *options.commandLine : setup::defaultCommandLine(target, *build);
  if (!setup::checkTarget(survey, target, *build, options.force, report) ||
      !setup::checkCommandLine(commandLine, report)) {
    co_return false;
  }

  printPlan(target, *build, commandLine, options.removable);
  if (options.dryRun) {
    printf("Nothing was written (--dry-run).\n");
    co_return true;
  }
  if (!co_await setup::install(services, target, *build, commandLine, options.removable)) {
    fprintf(stderr, "%s: the install did not finish.\n", kProgram);
    co_return false;
  }

  installed = true;
  printf("Installed.\n");

  // The firmware finds a removable disk's build by itself. Without an entry the build is installed
  // all the same.
  if (!options.removable && !co_await addEntry(services, *target.esp)) {
    printf("Until the firmware has an entry for %s, it will not start the installed build; Linux "
           "can make one:\n"
           "  sudo efibootmgr --create --disk /dev/<disk> --part <EFI partition number> "
           "--label %s --loader '%s'\n",
           setup::installedLoader().c_str(), setup::kEntryName, setup::installedLoader().c_str());
  }
  co_return true;
}

desktop::base::Async<bool> act(desktop::base::Executor &executor, const Options &options,
                               bool &installed) {
  desktop::disks::Console console(kProgram, advice);
  setup::Services services(executor, console);
  setup::Survey survey;
  if (!co_await services.connect() || !co_await setup::survey(services, survey)) {
    co_return false;
  }
  setup::RunningBuild running(services, survey);
  if (!co_await running.identify()) {
    co_return false;
  }

  if (options.list) {
    printList(survey, running);
    co_return co_await printEntries(services, survey);
  }
  if (options.confirm) {
    co_return confirmBoot(survey, console);
  }
  if (options.setCommandLine) {
    co_return setCommandLine(survey, *options.setCommandLine, console);
  }
  if (options.bootEntry) {
    const setup::Partition *esp = nullptr;
    co_return setup::findInstalled(survey, options.esp, esp, console) &&
        co_await addEntry(services, *esp);
  }
  if (options.markVolume) {
    co_return co_await markUserVolume(services, survey, *options.markVolume, options.marking);
  }
  co_return co_await install(services, survey, running, options, installed);
}

// Sets result to the exit status, and installed once a build has been written and flushed.
desktop::base::Task run(desktop::base::Executor &executor, const Options &options, int &result,
                        bool &installed) {
  result = co_await act(executor, options, installed) ? 0 : 1;
  executor.stop();
}

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(
      out,
      "usage: sysinstall --list\n"
      "       sysinstall --confirm\n"
      "       sysinstall --boot-entry [--esp PARTITION]\n"
      "       sysinstall --set-command-line TEXT\n"
      "       sysinstall --set-user-volume VOLUME | --clear-user-volume VOLUME\n"
      "       sysinstall [--from SOURCE | --update] [--slot PARTUUID] [--esp PARTITION]\n"
      "                  [--command-line TEXT] [--removable] [--force] [--reinstall] [--reboot]\n"
      "                  [--dry-run]\n"
      "Copies a build onto a disk it can boot from: the system volume into a GPT partition\n"
      "named \"%s\", and the boot files into \\EFI\\DesktopOS\\ on that disk's EFI\n"
      "system partition, or the one --esp names. The build is the running one unless --from\n"
      "or --update names another.\n"
      "  --list          show every partition and what it holds, and what the firmware\n"
      "                  starts, and write nothing\n"
      "  --confirm       say the running build reached the desktop, so the loader stops\n"
      "                  counting its boots and will not fall back to the previous build\n"
      "  --boot-entry    have the firmware start the installed build first, unless it has an\n"
      "                  entry for it, as an install without --removable does, and install\n"
      "                  nothing\n"
      "  --set-command-line TEXT\n"
      "                  change the command line beside the loader that started this boot,\n"
      "                  which its next boot reads, and install nothing\n"
      "  --set-user-volume VOLUME\n"
      "                  mark the volume, by its mount point, partition or unique GUID, as a\n"
      "                  user volume, which /User may link to from the next boot when the\n"
      "                  command line has no user=, and install nothing\n"
      "  --clear-user-volume VOLUME\n"
      "                  take that mark away\n"
      "  --from SOURCE   fetch the build from an http or https URL, or a directory, holding\n"
      "                  %s, as tools/publish.py serves it, and record SOURCE beside it\n"
      "  --update        fetch the build from the source recorded beside the installed one\n"
      "  --slot GUID     write this partition, by its unique GUID, instead of a named slot\n"
      "  --esp PARTITION write the boot files to this EFI system partition, on any disk, by\n"
      "                  its unique GUID or mount point; needed when the slots' disk has\n"
      "                  several and neither this boot's loader nor an installed build is\n"
      "                  on one of them\n"
      "  --command-line  the installed kernel command line; by default the running one, or\n"
      "                  with --from or --update the installed one\n"
      "  --removable     also write \\EFI\\BOOT\\, for a disk nothing else boots from\n"
      "  --force         overwrite a slot holding a volume that is not a system volume\n"
      "  --reinstall     install a build even if the disk already boots it\n"
      "  --reboot        restart the machine once the install has finished; not when it\n"
      "                  fails or finds the build already installed\n"
      "  --dry-run       say what would be written, and write nothing; a fetched build is\n"
      "                  still fetched and checked\n",
      setup::kSlotName, setup::kManifest);
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  Options options;
  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];
    if (argument == "--list") {
      options.list = true;
    } else if (argument == "--confirm") {
      options.confirm = true;
    } else if (argument == "--boot-entry") {
      options.bootEntry = true;
    } else if (argument == "--dry-run") {
      options.dryRun = true;
    } else if (argument == "--removable") {
      options.removable = true;
    } else if (argument == "--force") {
      options.force = true;
    } else if (argument == "--update") {
      options.update = true;
    } else if (argument == "--reinstall") {
      options.reinstall = true;
    } else if (argument == "--reboot") {
      options.reboot = true;
    } else if ((argument == "--from") && (index + 1 < argc)) {
      options.from = argv[++index];
    } else if ((argument == "--slot") && (index + 1 < argc)) {
      options.slot = argv[++index];
    } else if ((argument == "--esp") && (index + 1 < argc)) {
      options.esp = argv[++index];
    } else if ((argument == "--command-line") && (index + 1 < argc)) {
      options.commandLine = argv[++index];
    } else if ((argument == "--set-command-line") && (index + 1 < argc)) {
      options.setCommandLine = argv[++index];
    } else if (((argument == "--set-user-volume") || (argument == "--clear-user-volume")) &&
               (index + 1 < argc)) {
      options.marking = argument == "--set-user-volume";
      options.markVolume = argv[++index];
    } else if ((argument == "-h") || (argument == "--help")) {
      return usage(0);
    } else {
      fprintf(stderr, "sysinstall: %s is not an option.\n", argv[index]);
      return usage(1);
    }
  }

  // What --set-command-line, --set-user-volume and --clear-user-volume do alone.
  auto anythingElse = options.list || options.confirm || options.update || !options.from.empty() ||
                      options.commandLine || options.reboot || options.dryRun ||
                      options.removable || !options.slot.empty() || !options.esp.empty();
  if (options.bootEntry &&
      (options.list || options.confirm || options.update || !options.from.empty() ||
       options.commandLine || options.setCommandLine || options.markVolume || options.reboot ||
       options.dryRun || options.removable || !options.slot.empty())) {
    fprintf(stderr, "sysinstall: --boot-entry adds an entry alone, for the build --esp names.\n");
    return usage(1);
  }
  if (options.setCommandLine && (anythingElse || options.markVolume)) {
    fprintf(stderr, "sysinstall: --set-command-line changes the command line alone; to install "
                    "with one, --command-line gives it.\n");
    return usage(1);
  }
  if (options.markVolume && anythingElse) {
    fprintf(stderr, "sysinstall: --set-user-volume and --clear-user-volume change a volume's mark "
                    "alone.\n");
    return usage(1);
  }
  if (options.update && !options.from.empty()) {
    fprintf(stderr, "sysinstall: --update fetches from the remembered source; --from names one.\n");
    return usage(1);
  }
  if (options.reboot && (options.list || options.dryRun)) {
    fprintf(stderr, "sysinstall: --reboot restarts after an install; %s writes nothing.\n",
            options.list ? "--list" : "--dry-run");
    return usage(1);
  }
  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "sysinstall: could not create an executor.\n");
    return 1;
  }

  int result = 1;
  bool installed = false;
  executor.spawn(run(executor, options, result, installed));
  executor.run();
  if (!options.reboot || !installed) {
    return result;
  }

  printf("Restarting...\n");
  fflush(stdout);

  // Everything is written and flushed, so Power can end this program without waiting for it. A
  // restart returns only on failure, which leaves the install in place for a restart by hand.
  long error = 0;
  desktop::power::restart("sysinstall --reboot", error, true);
  fprintf(stderr, "sysinstall: the install finished, but restarting failed (%ld).\n", error);
  return 1;
}

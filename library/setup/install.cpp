/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Installing a build
 *   Desktop Setup Library
 **********************************************************/
#include "install.h"

#include <algorithm>
#include <base/commandline.h>

namespace desktop::setup {
namespace {

// Finds the EFI system partition the boot files go into: the one asked for, on any disk, since the
// boot archive finds its system volume by seal wherever it is; or else the one on `disk`, the
// slots'. Of several there, the one this boot's loader came from, or else the only one already
// holding an installed build, so an installed system updates with no more said.
bool findEsp(const Survey &survey, const std::string &asked, const std::string &disk, Target &into,
             Report &report) {
  if (!asked.empty()) {
    const auto *esp = find(survey, asked);
    if (!esp) {
      return report.fail(Problem::kNoPartition, "no partition is named %s", asked.c_str());
    }
    if (!esp->gpt || (esp->typeGuid != kEfiPartitionType)) {
      return report.fail("%s is not an EFI system partition", asked.c_str());
    }
    into.esp = esp;
    return true;
  }

  std::vector<const Partition *> esps;
  for (const auto &partition : survey.partitions) {
    if ((partition.disk == disk) && partition.gpt && (partition.typeGuid == kEfiPartitionType)) {
      esps.push_back(&partition);
    }
  }
  if (esps.empty()) {
    return report.fail(Problem::kNoEsp, "%s has no EFI system partition", disk.c_str());
  }
  if (esps.size() == 1) {
    into.esp = esps.front();
    return true;
  }

  Loader loader;
  SystemCallError error;
  (void)findLoader(survey, loader, error);
  std::vector<const Partition *> holding;
  for (const auto *esp : esps) {
    if (!loader.partition.empty() && sameText(esp->uniqueGuid, loader.partition)) {
      into.esp = esp;
      return true;
    }
    if (esp->mount && !readInstalled(esp->mount->target).seal.empty()) {
      holding.push_back(esp);
    }
  }
  if (holding.size() == 1) {
    into.esp = holding.front();
    return true;
  }

  std::string each;
  for (const auto *esp : esps) {
    each += (each.empty() ? "" : "; ") + esp->uniqueGuid + ", " + sizeText(esp->bytes()) + ", " +
            (esp->mount ? "at " + esp->mount->target : "not mounted");
  }
  return report.fail(Problem::kSeveralEsps, "%s has %zu EFI system partitions (%s), and %s",
                     disk.c_str(), esps.size(), each.c_str(),
                     holding.empty() ? "none holds an installed build"
                                     : "more than one holds a build");
}

// Chooses the EFI system partition, and reads what is installed on it.
bool chooseEsp(const Survey &survey, const std::string &asked, const std::string &disk,
               Target &into, Report &report) {
  if (!findEsp(survey, asked, disk, into, report)) {
    return false;
  }
  if (!into.esp->mount || !isFat(*into.esp->mount) || into.esp->mount->readOnly) {
    return report.fail(Problem::kEspNotMounted,
                       "the EFI system partition %s is not mounted as a writable FAT volume",
                       into.esp->name.c_str());
  }
  into.installed = readInstalled(into.esp->mount->target);
  return true;
}

// Chooses one of `slots`, all on one disk, once the EFI system partition is chosen: not the one
// holding the build that will be kept to fall back to, so that build keeps booting until the EFI
// system partition changes, and after. That is the installed one, unless it is still counting its
// boots, when it is the previous one. Among the rest, an empty one first, and the running one last,
// since checkTarget() turns it down.
bool chooseSlot(const Survey &survey, const std::vector<const Partition *> &slots, Target &into,
                Report &report) {
  const auto &installed = into.installed;
  auto kept = installed.counting ? installed.previousSeal : installed.seal;
  auto running = [&](const Partition *slot) {
    return survey.system && (slot->name == survey.system->source);
  };
  auto rank = [&](const Partition *slot) { return running(slot) ? 2 : slot->mount ? 1 : 0; };
  std::vector<const Partition *> free;
  for (const auto *slot : slots) {
    auto holds = slot->mount ? slot->mount->seal : std::string();
    if (kept.empty() || (holds != kept)) {
      free.push_back(slot);
    }
  }
  std::stable_sort(free.begin(), free.end(), [&](const Partition *left, const Partition *right) {
    return rank(left) < rank(right);
  });

  // The running build is the installed one and still counting its boots, so the only slot not
  // holding the previous build is the one it runs from.
  if (!free.empty() && running(free.front()) && installed.counting &&
      (installed.seal == survey.system->seal)) {
    return report.fail(Problem::kUnconfirmed, "the running build has not been kept yet, and the "
                                              "other system partition holds its fallback");
  }

  // Every slot holds the kept build. With two copies, the one not running is written, and the
  // other still boots; with one, the disk boots nothing until the install finishes.
  if (free.empty()) {
    for (const auto *slot : slots) {
      if (!running(slot)) {
        free.push_back(slot);
      }
    }
    into.lastCopy = slots.size() == 1;
  }
  into.slot = free.empty() ? slots.front() : free.front();
  return true;
}

// Keeps what is reported as obstacles.
class Collector : public Report {
public:
  void problem(Problem kind, const std::string &text) override { found.push_back({kind, text}); }
  void step(const std::string &) override {}
  void progress(Stage, const std::string &, uint64_t, uint64_t) override {}

  std::vector<Obstacle> found;
};
} // namespace

bool findInstalled(const Survey &survey, const std::string &asked, const Partition *&esp,
                   Report &report) {
  auto holds = [](const Partition &partition) {
    return partition.gpt && (partition.typeGuid == kEfiPartitionType) && partition.mount &&
           !readInstalled(partition.mount->target).seal.empty();
  };
  if (!asked.empty()) {
    esp = find(survey, asked);
    if (!esp) {
      return report.fail(Problem::kNoPartition, "no partition is named %s", asked.c_str());
    }
    return holds(*esp) ||
           report.fail("%s is not an EFI system partition holding an installed build",
                       asked.c_str());
  }

  Loader loader;
  SystemCallError error;
  (void)findLoader(survey, loader, error);
  std::vector<const Partition *> holding;
  for (const auto &partition : survey.partitions) {
    if (!holds(partition)) {
      continue;
    }
    if (!loader.partition.empty() && sameText(partition.uniqueGuid, loader.partition)) {
      esp = &partition;
      return true;
    }
    holding.push_back(&partition);
  }
  if (holding.empty()) {
    return report.fail("no EFI system partition holds an installed build");
  }
  esp = holding.front();
  return (holding.size() == 1) ||
         report.fail(Problem::kSeveralEsps, "%zu EFI system partitions hold an installed build",
                     holding.size());
}

namespace {

// Copies the system volume into the slot, then reads both back and compares them.
base::Async<bool> writeSlot(Services &services, const Partition &slot, Build &build) {
  auto &report = services.report();
  const auto *name = slot.name.c_str();
  auto request = services.volumes().claimRequest();
  request.setName(name);
  auto claimed = co_await request.send();
  if (!claimed.ok()) {
    co_return report.fail("claiming %s failed (%ld)", name, static_cast<long>(claimed.status()));
  }
  Blocks disk(services, claimed.handles.volume.take(), slot.blockSize);

  // What is written, and what the slot reads back.
  auto writing = co_await borrow(disk, Build::kReadSize);
  auto checking = co_await borrow(disk, Build::kReadSize);
  if (!writing || !checking) {
    co_return false;
  }

  auto total = build.systemBytes();
  for (uint64_t at = 0; at < total; at += Build::kReadSize) {
    auto size = std::min<uint64_t>(Build::kReadSize, total - at);
    if (!co_await build.read(at, size, writing->bytes) ||
        !co_await transfer(disk, true, at, size, *writing)) {
      co_return false;
    }
    report.progress(Stage::kWriting, slot.name, at + size, total);
  }
  if (!co_await flush(disk, slot.name)) {
    co_return false;
  }

  for (uint64_t at = 0; at < total; at += Build::kReadSize) {
    auto size = std::min<uint64_t>(Build::kReadSize, total - at);
    if (!co_await build.read(at, size, writing->bytes) ||
        !co_await transfer(disk, false, at, size, *checking)) {
      co_return false;
    }
    if (memcmp(writing->bytes, checking->bytes, size)) {
      co_return report.fail("%s reads back differently at byte %llu", name,
                            static_cast<unsigned long long>(at));
    }
    report.progress(Stage::kChecking, slot.name, at + size, total);
  }
  report.done("read back and compared");

  // The rest of the slot holds what an earlier install left, which nothing reads, since the volume
  // is fitted to its contents. A disk that discards is told so; one that cannot refuses, which is
  // no reason to fail, and neither is a discard that fails.
  auto first = (total + slot.blockSize - 1) / slot.blockSize;
  if ((first < slot.blockCount) && co_await discard(disk, first, slot.blockCount)) {
    report.done("discarded the rest of the slot");
  }

  // Closing the claim returns the partition, and the VFS mounts what was written.
  disk.transport->stop();
  co_return true;
}

// Waits for the VFS to find the slot just written, which it does once the claim is closed, and has
// it check the volume's contents against its seal, as the next boot will, so a slot that would not
// boot is found before the EFI system partition names it.
base::Async<bool> verifySlot(Services &services, const Partition &slot, const std::string &seal) {
  auto &report = services.report();
  auto mount = co_await mountedAgain(services, slot);
  if (!mount) {
    co_return report.fail("the slot written was not found again, so its seal is unverified");
  }
  if (mount->seal != seal) {
    co_return report.fail("%s is sealed %s after writing, not %s", mount->source.c_str(),
                          mount->seal.c_str(), seal.c_str());
  }
  auto request = services.vfs().verifySystemRequest();
  request.setSource(mount->source.c_str());
  auto answer = co_await request.send();
  if (!answer.ok()) {
    co_return report.fail((answer.status() == SystemCallError::kBadFormat)
                              ? "%s, the slot written, does not match its seal (%ld)"
                              : "%s, the slot written, could not be checked (%ld)",
                          mount->source.c_str(), static_cast<long>(answer.status()));
  }
  report.done("%s matches its seal", mount->source.c_str());
  co_return true;
}
} // namespace

bool chooseTarget(const Survey &survey, const Choice &choice, uint64_t systemBytes, Target &into,
                  Report &report) {
  std::vector<const Partition *> slots;
  for (const auto &partition : survey.partitions) {
    if ((choice.disk.empty() || (partition.disk == choice.disk)) &&
        (choice.slot.empty() ? isSlot(partition) : sameText(partition.uniqueGuid, choice.slot))) {
      slots.push_back(&partition);
    }
  }
  if (slots.empty() && !choice.slot.empty()) {
    return report.fail(Problem::kNoPartition, "no partition has the unique GUID %s",
                       choice.slot.c_str());
  }
  if (slots.empty()) {
    return report.fail(Problem::kNoSlot,
                       "no disk has a system partition. Create one or two, larger than this "
                       "build's %s to leave room for later ones",
                       sizeText(systemBytes).c_str());
  }
  for (const auto *slot : slots) {
    if (slot->disk != slots.front()->disk) {
      return report.fail(Problem::kSlotsApart, "slots are on more than one disk");
    }
  }

  return chooseEsp(survey, choice.esp, slots.front()->disk, into, report) &&
         chooseSlot(survey, slots, into, report);
}

bool checkTarget(const Survey &survey, const Target &target, const Build &build, bool overwrite,
                 Report &report) {
  const auto &slot = *target.slot;
  auto systemBytes = build.systemBytes();
  const auto *name = slot.name.c_str();
  if (slot.medium == ::Medium::MEMORY) {
    return report.fail("%s is a RAM disk and does not survive a restart", name);
  }
  if (survey.system && (slot.name == survey.system->source)) {
    return report.fail(Problem::kRunningSystem, "%s is the running system volume", name);
  }
  if (survey.user && (slot.name == survey.user->source)) {
    return report.fail(Problem::kUserVolume, "%s holds /User", name);
  }
  if (slot.bytes() < systemBytes) {
    return report.fail(Problem::kSlotTooSmall, "%s is %s, and the system volume needs %s", name,
                       sizeText(slot.bytes()).c_str(), sizeText(systemBytes).c_str());
  }
  if (slot.mount && ((slot.mount->format != "desktopfs") || slot.mount->seal.empty()) &&
      !overwrite) {
    return report.fail(Problem::kHolds,
                       "%s holds a %s volume labeled \"%s\" that is not a system volume", name,
                       slot.mount->format.c_str(), slot.mount->label.c_str());
  }

  const auto &esp = *target.esp->mount;
  if (target.installed.foreign && !overwrite) {
    return report.fail(Problem::kHolds, "%s/%s holds another system's loader", esp.target.c_str(),
                       kInstallDirectory);
  }

  // The new boot files are written whole beside those there are, of which one set goes once they
  // are in place.
  if (esp.free && (*esp.free < build.bootBytes())) {
    return report.fail(
        Problem::kNoSpace, "the EFI system partition at %s has %s free, and the boot files need %s",
        esp.target.c_str(), sizeText(*esp.free).c_str(), sizeText(build.bootBytes()).c_str());
  }
  return true;
}

std::vector<Obstacle> obstacles(const Survey &survey, const Disk &disk, const Build &build,
                                Target &into) {
  into = {};
  Collector said;
  std::vector<const Partition *> slots;
  for (const auto *partition : partitionsOf(survey, disk)) {
    if (isSlot(*partition)) {
      slots.push_back(partition);
    }
  }

  // A Mac's disk takes a system in slots made in macOS, though nothing here changes its table.
  if ((slots.empty() || !disk.apple) && !canPartition(disk, said)) {
    return said.found;
  }
  if (disk.scheme != ::Scheme::GPT) {
    said.fail(Problem::kNoTable, "%s has no GUID partition table", disk.name.c_str());
    return said.found;
  }

  if (slots.empty()) {
    said.fail(Problem::kNoSlot, "%s has no system partition", disk.name.c_str());
  }
  if (chooseEsp(survey, "", disk.name, into, said) && !slots.empty() &&
      chooseSlot(survey, slots, into, said)) {
    checkTarget(survey, into, build, false, said);
  }
  return said.found;
}

bool alreadyInstalled(const Survey &survey, const Target &target, const Build &build) {
  if ((target.installed.seal != build.seal()) ||
      !holdsBootFiles(target.esp->mount->target, build.digests())) {
    return false;
  }
  return std::any_of(survey.partitions.begin(), survey.partitions.end(), [&](const auto &slot) {
    return (slot.disk == target.slot->disk) && isSlot(slot) && slot.mount &&
           (slot.mount->seal == build.seal());
  });
}

std::string defaultCommandLine(const Target &target, const Build &build) {
  auto keeps = !build.source().empty() && target.installed.hasCommandLine;
  return keeps ? target.installed.commandLine : base::commandLine();
}

std::string recordedSource(const Target &target, const Build &build) {
  auto source = build.source();
  return source.empty() ? target.installed.source : source;
}

base::Async<bool> install(Services &services, const Target &target, Build &build,
                          const std::string &commandLine, bool removable) {
  auto &report = services.report();
  if (!co_await writeSlot(services, *target.slot, build) ||
      !co_await verifySlot(services, *target.slot, build.seal())) {
    co_return false;
  }

  const auto &root = target.esp->mount->target;
  BootSettings settings{commandLine, recordedSource(target, build)};
  if (!writeBuild(root, kInstallDirectory, build.files(), settings, report)) {
    co_return false;
  }
  if (removable && kUsesBootEntries) {
    auto directory = root + "/" + kRemovableDirectory;
    if (build.source().empty() && (directory == build.location())) {
      report.done("%s already holds this build", directory.c_str());
    } else if (!writeBuild(root, kRemovableDirectory, build.files(), settings, report)) {
      co_return false;
    }
  }

  auto flushed = co_await services.vfs().flushRequest().send();
  if (!flushed.ok() || flushed.results().getFailed()) {
    co_return report.fail("flushing the volumes afterwards failed");
  }
  co_return true;
}

base::Async<bool> markUserVolume(Services &services, const Mount &mount, bool marking) {
  auto request = services.vfs().setUserVolumeRequest();
  request.setTarget(mount.target.c_str());
  request.setUserVolume(marking);
  auto answer = co_await request.send();
  if (answer.ok()) {
    co_return true;
  }

  auto status = answer.status();
  const auto *verb = marking ? "marked" : "unmarked";
  if (status == SystemCallError::kAccessDenied) {
    co_return services.report().fail(Problem::kDenied,
                                     "%s could not be %s: this program was not given vfs:boot",
                                     mount.target.c_str(), verb);
  }
  co_return services.report().fail(
      "%s could not be %s: %s", mount.target.c_str(), verb,
      (status == SystemCallError::kNoCall)
          ? "only a desktopfs volume the system writes can be marked, not a sealed one, a "
            "snapshot, a replica or a locked one"
          : "it failed; the log says why");
}
} // namespace desktop::setup

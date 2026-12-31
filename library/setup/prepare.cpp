/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Preparing a disk for an install
 *   Desktop Setup Library
 **********************************************************/
#include "prepare.h"

#include <algorithm>

namespace desktop::setup {
namespace {

// Takes `bytes` from the first space with room for it.
bool take(std::vector<Space> &spaces, const Disk &disk, uint64_t bytes, std::vector<Space> &into) {
  auto count = bytes / disk.blockSize;
  for (auto &space : spaces) {
    if (space.count >= count) {
      into.push_back({space.first, count});
      space.first += count;
      space.count -= count;
      return true;
    }
  }
  return false;
}

bool noRoom(const Disk &disk, const std::vector<Space> &spaces, const char *what, uint64_t bytes,
            Report &report) {
  uint64_t most = 0;
  for (const auto &space : spaces) {
    most = std::max(most, space.count * disk.blockSize);
  }
  return report.fail(
      Problem::kNoSpace, "%s needs %s of free space for %s, and the most it has is %s",
      disk.name.c_str(), sizeText(bytes).c_str(), what, most ? sizeText(most).c_str() : "none");
}
} // namespace

bool hasUserVolume(const Survey &survey, const Disk &disk) {
  auto partitions = partitionsOf(survey, disk);
  return std::any_of(partitions.begin(), partitions.end(), [&](const Partition *partition) {
    return (partition->mount && partition->mount->userVolume) ||
           (survey.user && (survey.user->source == partition->name));
  });
}

bool plan(const Survey &survey, const Disk &disk, bool erased, bool user, Preparation &into,
          Report &report) {
  into = {};
  if (!canPartition(disk, report)) {
    return false;
  }
  if (!erased && (disk.scheme != ::Scheme::GPT)) {
    return report.fail(Problem::kNoTable, "%s has no GUID partition table", disk.name.c_str());
  }

  auto spaces = erased ? emptySpace(disk) : freeSpace(survey, disk);
  auto partitions = erased ? std::vector<const Partition *>() : partitionsOf(survey, disk);
  auto hasEfi = std::any_of(partitions.begin(), partitions.end(), [](const Partition *partition) {
    return partition->typeGuid == kEfiPartitionType;
  });
  auto slots = static_cast<size_t>(
      std::count_if(partitions.begin(), partitions.end(),
                    [](const Partition *partition) { return isSlot(*partition); }));

  if (!hasEfi && !take(spaces, disk, kEfiBytes, into.efi)) {
    return noRoom(disk, spaces, "an EFI system partition", kEfiBytes, report);
  }
  while ((slots + into.slots.size() < kSlots) && take(spaces, disk, kSlotBytes, into.slots)) {
  }
  if (!slots && into.slots.empty()) {
    return noRoom(disk, spaces, "the system", kSlotBytes, report);
  }
  if (!user) {
    return true;
  }
  auto largest =
      std::max_element(spaces.begin(), spaces.end(), [](const Space &left, const Space &right) {
        return left.count < right.count;
      });
  if ((largest == spaces.end()) || (largest->count * disk.blockSize < kUserBytes)) {
    return noRoom(disk, spaces, "a user volume", kUserBytes, report);
  }
  into.user.push_back(*largest);
  return true;
}

base::Async<bool> prepare(Services &services, const Survey &survey, const Disk &disk,
                          const Preparation &preparation, const NewVolume &volume,
                          Formatted &into) {
  auto &report = services.report();
  NewVolume efi;
  efi.kind = Kind::kFat;
  efi.label = "EFI";
  if (!randomUuid(efi.uuid)) {
    co_return report.fail("no identity could be made for the EFI system partition");
  }

  std::vector<PlacedPartition> placed;
  for (const auto &space : preparation.efi) {
    placed.push_back({typeOf(Use::kEfi), "EFI System", space});
  }
  for (const auto &space : preparation.slots) {
    placed.push_back({typeOf(Use::kSystem), kSlotName, space});
  }
  for (const auto &space : preparation.user) {
    placed.push_back({typeOf(Use::kDesktop), volume.label, space});
  }
  auto name = disk.name;
  if (!co_await createPartitions(services, survey, disk, placed)) {
    co_return false;
  }
  report.done("made %zu partitions on %s", placed.size(), name.c_str());

  // Formatting one gives it another name in the partition layer, so each is found by where it is.
  auto make = [&](const Space &space, const NewVolume &kind, Formatted &made) -> base::Async<bool> {
    Survey after;
    if (!co_await setup::survey(services, after)) {
      co_return false;
    }
    for (const auto &partition : after.partitions) {
      if ((partition.disk == name) && (partition.firstBlock == space.first)) {
        co_return canFormat(after, partition, kind, report) &&
            co_await format(services, partition, kind, made);
      }
    }
    co_return report.fail("%s has gone", name.c_str());
  };
  for (const auto &space : preparation.efi) {
    Formatted made;
    if (!co_await make(space, efi, made)) {
      co_return false;
    }
  }
  for (const auto &space : preparation.user) {
    if (!co_await make(space, volume, into)) {
      co_return false;
    }
  }
  co_return true;
}
} // namespace desktop::setup

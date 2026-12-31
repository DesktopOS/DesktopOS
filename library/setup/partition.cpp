/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Partitioning a disk
 *   Desktop Setup Library
 **********************************************************/
#include "partition.h"

#include <algorithm>
#include <utility>

namespace desktop::setup {
namespace {

constexpr const char *kBasicDataType = "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7";

struct KnownType {
  const char *guid;
  const char *name;
};
constexpr KnownType kKnownTypes[] = {
    {kEfiPartitionType, "EFI system"},
    {kSystemPartitionType, "DesktopOS system"},
    {kVolumePartitionType, "DesktopOS volume"},
    {"0fc63daf-8483-4772-8e79-3d69d8477de4", "Linux filesystem"},
    {kBasicDataType, "Basic data"},
    {"e3c9e316-0b5c-4db8-817d-f92df00215ae", "Microsoft reserved"},
    {"de94bba4-06d1-4d40-a16a-bfd50179d6ac", "Windows recovery"},
    {"0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", "Linux swap"},
    {"48465300-0000-11aa-aa11-00306543ecac", "Apple HFS+"},
    {"7c3457ef-0000-11aa-aa11-00306543ecac", "Apple APFS"},
};

// One partition of a layout, as VolumeRegistry.layOut takes it. A new one has no unique GUID.
struct Entry {
  std::string unique;
  std::string type;
  std::string name;
  uint64_t first = 0;
  uint64_t count = 0;
};

uint64_t alignment(const Disk &disk) {
  return std::max<uint64_t>(kAlignment / std::max(disk.blockSize, 1u), 1);
}

std::vector<Entry> entriesOf(const Survey &survey, const Disk &disk) {
  std::vector<Entry> entries;
  for (const auto *partition : partitionsOf(survey, disk)) {
    entries.push_back({partition->uniqueGuid, partition->typeGuid, partition->label,
                       partition->firstBlock, partition->blockCount});
  }
  return entries;
}

// Adds what there is of [from, to) on megabyte boundaries.
void addSpace(const Disk &disk, uint64_t from, uint64_t to, std::vector<Space> &into) {
  auto unit = alignment(disk);
  auto first = (from + unit - 1) / unit * unit;
  auto end = to / unit * unit;
  if (end > first) {
    into.push_back({first, end - first});
  }
}

bool hasTable(const Disk &disk, Report &report) {
  if (!canPartition(disk, report)) {
    return false;
  }
  if (disk.scheme != ::Scheme::GPT) {
    return report.fail(Problem::kNoTable, "%s has no GUID partition table", disk.name.c_str());
  }
  return true;
}

const Disk *diskOf(const Survey &survey, const Partition &partition, Report &report) {
  for (const auto &disk : survey.disks) {
    if (disk.name == partition.disk) {
      return hasTable(disk, report) ? &disk : nullptr;
    }
  }
  report.fail("%s is on a disk that has gone", partition.name.c_str());
  return nullptr;
}

base::Async<bool> layOut(Services &services, const Disk &disk, bool fresh,
                         std::vector<Entry> entries) {
  auto request = services.volumes().layOutRequest();
  request.setDisk(disk.name.c_str());
  request.setTable(disk.table);
  request.setFresh(fresh);
  auto into = request.initPartitions(static_cast<unsigned>(entries.size()));
  for (unsigned index = 0; index < entries.size(); ++index) {
    into[index].setUniqueGuid(entries[index].unique.c_str());
    into[index].setTypeGuid(entries[index].type.c_str());
    into[index].setName(entries[index].name.c_str());
    into[index].setFirstBlock(entries[index].first);
    into[index].setBlockCount(entries[index].count);
  }

  auto &report = services.report();
  const auto *name = disk.name.c_str();
  auto answer = co_await request.send();
  if (answer.ok()) {
    co_return true;
  }
  switch (answer.status()) {
  case SystemCallError::kAccessDenied:
    co_return report.fail(Problem::kDenied, "this program was not given volumes:partition");
  case SystemCallError::kBusy:
    co_return report.fail("another program is writing to a partition on %s, or changing its table",
                          name);
  case SystemCallError::kNotReady:
    co_return report.fail("%s's partitions have changed since they were listed", name);
  case SystemCallError::kNotFound:
  case SystemCallError::kCanceled:
    co_return report.fail("%s has gone", name);
  case SystemCallError::kInvalid:
    co_return report.fail("%s cannot have that layout; the system log says why", name);
  default:
    co_return report.fail("writing %s's partition table failed (%ld)", name,
                          static_cast<long>(answer.status()));
  }
}

// `bytes` in a disk's blocks, rounded up to a megabyte. Zero if that is more than there are.
uint64_t blocksFor(const Disk &disk, uint64_t bytes) {
  auto blocks = bytes / disk.blockSize + ((bytes % disk.blockSize) ? 1 : 0);
  auto unit = alignment(disk);
  return (blocks > disk.blockCount) ? 0 : (blocks + unit - 1) / unit * unit;
}
} // namespace

bool canPartition(const Disk &disk, Report &report) {
  if (disk.medium == ::Medium::MEMORY) {
    return report.fail("%s is a RAM disk and is lost when the computer stops", disk.name.c_str());
  }
  if (disk.readOnly) {
    return report.fail("%s cannot be written", disk.name.c_str());
  }
  if (disk.apple) {
    return report.fail("%s has a Mac's partitions. Change them in macOS", disk.name.c_str());
  }
  if (!disk.endUsable) {
    return report.fail("%s is too small for a partition table, or has an unsupported block size",
                       disk.name.c_str());
  }
  return true;
}

const char *typeOf(Use use) {
  switch (use) {
  case Use::kFat:
    return kBasicDataType;
  case Use::kEfi:
    return kEfiPartitionType;
  case Use::kSystem:
    return kSystemPartitionType;
  case Use::kDesktop:
    break;
  }
  return kVolumePartitionType;
}

bool isSlot(const Partition &partition) {
  return partition.gpt &&
         ((partition.typeGuid == kSystemPartitionType) || (partition.label == kSlotName));
}

std::string typeName(std::string_view guid) {
  for (const auto &known : kKnownTypes) {
    if (sameText(known.guid, guid)) {
      return known.name;
    }
  }
  // Every type Apple gives out ends alike (isAppleType in services/volumes/guidtable.h).
  return lower(std::string(guid)).ends_with("-11aa-aa11-00306543ecac") ? "Apple" : "";
}

std::vector<Space> freeSpace(const Survey &survey, const Disk &disk) {
  std::vector<Space> spaces;
  if (disk.scheme != ::Scheme::GPT) {
    return spaces;
  }
  auto at = disk.firstUsable;
  for (const auto *partition : partitionsOf(survey, disk)) {
    addSpace(disk, at, partition->firstBlock, spaces);
    at = std::max(at, partition->firstBlock + partition->blockCount);
  }
  addSpace(disk, at, disk.endUsable, spaces);
  return spaces;
}

std::vector<Space> emptySpace(const Disk &disk) {
  std::vector<Space> spaces;
  addSpace(disk, disk.firstUsable, disk.endUsable, spaces);
  return spaces;
}

uint64_t reach(const Survey &survey, const Partition &partition) {
  auto end = partition.firstBlock + partition.blockCount;
  for (const auto &disk : survey.disks) {
    if (disk.name != partition.disk) {
      continue;
    }
    auto limit = disk.endUsable;
    for (const auto *other : partitionsOf(survey, disk)) {
      if (other->firstBlock >= end) {
        limit = std::min(limit, other->firstBlock);
      }
    }
    limit = limit / alignment(disk) * alignment(disk);
    return std::max(limit, end) - partition.firstBlock;
  }
  return partition.blockCount;
}

base::Async<bool> createTable(Services &services, const Survey &survey, const Disk &disk) {
  if (!canPartition(disk, services.report())) {
    co_return false;
  }
  for (const auto *partition : partitionsOf(survey, disk)) {
    if (!canDelete(survey, *partition, services.report())) {
      co_return false;
    }
  }
  co_return co_await layOut(services, disk, true, {});
}

base::Async<bool> createPartition(Services &services, const Survey &survey, const Disk &disk,
                                  const NewPartition &wanted, std::string &made) {
  auto &report = services.report();
  if (!hasTable(disk, report)) {
    co_return false;
  }

  auto spaces = freeSpace(survey, disk);
  if (wanted.first) {
    std::erase_if(spaces, [&](const Space &space) { return space.first != *wanted.first; });
  }
  Space place;
  if (wanted.bytes) {
    auto blocks = blocksFor(disk, wanted.bytes);
    auto found = std::find_if(spaces.begin(), spaces.end(), [&](const Space &space) {
      return blocks && (space.count >= blocks);
    });
    if (found != spaces.end()) {
      place = {found->first, blocks};
    }
  } else {
    auto largest =
        std::max_element(spaces.begin(), spaces.end(), [](const Space &left, const Space &right) {
          return left.count < right.count;
        });
    if (largest != spaces.end()) {
      place = *largest;
    }
  }
  if (!place.count) {
    uint64_t most = 0;
    for (const auto &space : spaces) {
      most = std::max(most, space.count * disk.blockSize);
    }
    if (!most) {
      co_return report.fail(Problem::kNoSpace, "%s has no free space", disk.name.c_str());
    }
    co_return report.fail(Problem::kNoSpace, "%s has no free space of %s; the largest is %s",
                          disk.name.c_str(), sizeText(wanted.bytes).c_str(),
                          sizeText(most).c_str());
  }

  auto entries = entriesOf(survey, disk);
  entries.push_back({"", wanted.type, wanted.name, place.first, place.count});
  auto name = disk.name;
  if (!co_await layOut(services, disk, false, std::move(entries))) {
    co_return false;
  }

  Survey after;
  if (!co_await setup::survey(services, after)) {
    co_return false;
  }
  for (const auto &partition : after.partitions) {
    if ((partition.disk == name) && (partition.firstBlock == place.first)) {
      made = partition.name;
      co_return true;
    }
  }
  co_return report.fail("%s has gone", name.c_str());
}

base::Async<bool> createPartitions(Services &services, const Survey &survey, const Disk &disk,
                                   const std::vector<PlacedPartition> &wanted) {
  if (!hasTable(disk, services.report())) {
    co_return false;
  }
  auto entries = entriesOf(survey, disk);
  for (const auto &each : wanted) {
    entries.push_back({"", each.type, each.name, each.space.first, each.space.count});
  }
  co_return co_await layOut(services, disk, false, std::move(entries));
}

bool canDelete(const Survey &survey, const Partition &partition, Report &report) {
  if (survey.system && (survey.system->source == partition.name)) {
    return report.fail(Problem::kRunningSystem, "%s holds the running system volume",
                       partition.name.c_str());
  }
  if (survey.user && (survey.user->source == partition.name)) {
    return report.fail(Problem::kUserVolume, "%s holds /User", partition.name.c_str());
  }
  return true;
}

base::Async<bool> deletePartition(Services &services, const Survey &survey,
                                  const Partition &partition) {
  auto &report = services.report();
  if (!canDelete(survey, partition, report)) {
    co_return false;
  }
  const auto *disk = diskOf(survey, partition, report);
  if (!disk) {
    co_return false;
  }
  auto entries = entriesOf(survey, *disk);
  std::erase_if(entries, [&](const Entry &entry) { return entry.unique == partition.uniqueGuid; });
  co_return co_await layOut(services, *disk, false, std::move(entries));
}

base::Async<bool> renamePartition(Services &services, const Survey &survey,
                                  const Partition &partition, const std::string &name) {
  const auto *disk = diskOf(survey, partition, services.report());
  if (!disk) {
    co_return false;
  }
  auto entries = entriesOf(survey, *disk);
  for (auto &entry : entries) {
    if (entry.unique == partition.uniqueGuid) {
      entry.name = name;
    }
  }
  co_return co_await layOut(services, *disk, false, std::move(entries));
}

base::Async<bool> growPartition(Services &services, const Survey &survey,
                                const Partition &partition, uint64_t bytes) {
  auto &report = services.report();
  const auto *disk = diskOf(survey, partition, report);
  if (!disk) {
    co_return false;
  }
  auto most = reach(survey, partition);
  auto count = bytes ? blocksFor(*disk, bytes) : most;
  if (bytes && (count < partition.blockCount) && count) {
    co_return report.fail("%s is %s already, and cannot be made shorter", partition.name.c_str(),
                          sizeText(partition.bytes()).c_str());
  }
  if (!count || (count > most)) {
    co_return report.fail(Problem::kNoSpace, "there is room after %s for it to be %s at most",
                          partition.name.c_str(), sizeText(most * disk->blockSize).c_str());
  }
  if (count == partition.blockCount) {
    if (bytes) {
      co_return true;
    }
    co_return report.fail(Problem::kNoSpace, "there is no free space after %s",
                          partition.name.c_str());
  }
  auto entries = entriesOf(survey, *disk);
  for (auto &entry : entries) {
    if (entry.unique == partition.uniqueGuid) {
      entry.count = count;
    }
  }
  co_return co_await layOut(services, *disk, false, std::move(entries));
}
} // namespace desktop::setup

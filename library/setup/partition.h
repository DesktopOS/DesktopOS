/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Partitioning a disk
 *   Desktop Setup Library
 **********************************************************/
#pragma once
#include "disks.h"

#include <base/async.h>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Changes what partitions a disk has, through the partition layer, which writes its table. Nothing
// is moved or made shorter. Each change is to the table the survey found: one that has changed
// since is refused, and the disks have to be surveyed again after each.
//
// What a partition that goes holds is for the program to ask about first (holdings() in format.h).
// The running system's partition and /User's are always refused. See
// services/storage.md#partitioning-a-disk.
namespace desktop::setup {

// Partitions start and end on a megabyte boundary, as every partitioning tool places them.
inline constexpr uint64_t kAlignment = 1024 * 1024;

// What a partition is for, as its type says. A system slot and any other desktopfs volume have
// types of their own (services/storage.md#partition-types).
enum class Use {
  kSystem,
  kDesktop,
  kFat,
  kEfi,
};
const char *typeOf(Use use);

// Whether a disk is one whose table can be changed at all. Reported if not.
bool canPartition(const Disk &disk, Report &report);

// A system slot, which an install writes a system volume into, is a GPT partition of its type, or
// of this name, which partitioning tools that know nothing of the type can give one.
inline constexpr const char *kSlotName = "Desktop System";
bool isSlot(const Partition &partition);

// What a type GUID is called, or empty for one this does not know.
std::string typeName(std::string_view guid);

// Blocks of a disk that no partition has.
struct Space {
  uint64_t first = 0;
  uint64_t count = 0;
};

// Where a disk with a GUID partition table has room for a partition, in order.
std::vector<Space> freeSpace(const Survey &survey, const Disk &disk);

// The same of the disk with an empty table, whatever it has now.
std::vector<Space> emptySpace(const Disk &disk);

// How many blocks a partition could reach, with what is free after it.
uint64_t reach(const Survey &survey, const Partition &partition);

// Gives a disk a new GUID partition table with no partitions, whatever it held.
base::Async<bool> createTable(Services &services, const Survey &survey, const Disk &disk);

// A partition to make.
struct NewPartition {
  std::string type;
  std::string name;

  // Rounded up to a megabyte; zero for all of the largest space there is.
  uint64_t bytes = 0;

  // The free space to make it in, by its first block as freeSpace() gives it, or any.
  std::optional<uint64_t> first;
};

// Makes a partition, empty, in the first space with room for it that `wanted` allows. `made`
// receives its name in the partition layer.
base::Async<bool> createPartition(Services &services, const Survey &survey, const Disk &disk,
                                  const NewPartition &wanted, std::string &made);

// A partition to make in blocks that are free and start on a megabyte, as freeSpace() gives them.
struct PlacedPartition {
  std::string type;
  std::string name;
  Space space;
};

// Makes several partitions, empty, in one change to the table.
base::Async<bool> createPartitions(Services &services, const Survey &survey, const Disk &disk,
                                   const std::vector<PlacedPartition> &wanted);

// Whether the running system can do without a partition, as deletePartition() and createTable()
// check of each that goes. Reported if not.
bool canDelete(const Survey &survey, const Partition &partition, Report &report);

base::Async<bool> deletePartition(Services &services, const Survey &survey,
                                  const Partition &partition);

// Changes the name in the partition table. That of the volume in it is the volume's own.
base::Async<bool> renamePartition(Services &services, const Survey &survey,
                                  const Partition &partition, const std::string &name);

// Makes a partition `bytes` long, rounded up to a megabyte, or as long as there is room for if that
// is zero. A desktopfs volume in it fills it the next time it is mounted.
base::Async<bool> growPartition(Services &services, const Survey &survey,
                                const Partition &partition, uint64_t bytes);
} // namespace desktop::setup

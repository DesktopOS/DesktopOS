/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The firmware's boot entries
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// What a UEFI firmware starts: its `Boot####` variables, each an EFI_LOAD_OPTION, and `BootOrder`,
// the numbers of those it tries, in order. Kept apart from the service, which reads and writes the
// variables, so it can be tested on the build machine (services/volumes/bootentry_test.cpp). See
// services/storage.md#boot-entries.
namespace desktop::volumes {

// The loader a boot entry starts: a file on a partition of a GUID partition table. `unique` is the
// partition's GUID as a GPT stores it, and `path` the file's, as `\EFI\DesktopOS\BOOTX64.EFI`.
struct BootLoader {
  uint8_t unique[16] = {};
  std::string path;
};

struct BootEntry {
  // Whether the firmware starts it in its turn, rather than passing over it.
  bool active = false;

  std::string description;

  // Whether it starts a file on a partition, which one the firmware makes for a network card or a
  // whole disk does not.
  bool hasLoader = false;
  BootLoader loader;
};

// False for a variable that is not an EFI_LOAD_OPTION.
bool readBootEntry(const uint8_t *from, size_t size, BootEntry &entry);

// An active entry's variable. `number` is the partition's place in its table, from 1, and `first`
// and `count` its blocks, which the firmware may check or ignore. Empty if `description` or the
// path is not UTF-8.
std::vector<uint8_t> writeBootEntry(std::string_view description, const BootLoader &loader,
                                    uint32_t number, uint64_t first, uint64_t count);

// Whether two entries start the same file. FAT names have no case, and some firmware leaves out a
// path's first backslash.
bool sameLoader(const BootLoader &one, const BootLoader &other);

// The firmware's variables. A read of one that is not there is kNotFound.
class BootVariables {
public:
  virtual ~BootVariables() = default;
  virtual SystemCallError readEntry(uint16_t number, std::vector<uint8_t> &into) = 0;
  virtual SystemCallError readOrder(std::vector<uint8_t> &into) = 0;

  // No bytes deletes an entry.
  virtual SystemCallError writeEntry(uint16_t number, const std::vector<uint8_t> &from) = 0;
  virtual SystemCallError writeOrder(const std::vector<uint8_t> &from) = 0;
};

struct NumberedEntry {
  uint16_t number = 0;
  BootEntry entry;
};

// The entries the firmware tries, in order. One whose variable is missing or unreadable is left
// out.
SystemCallError listBootEntries(BootVariables &variables, std::vector<NumberedEntry> &into);

// An entry to add; see writeBootEntry().
struct NewBootEntry {
  std::string description;
  BootLoader loader;
  uint32_t partition = 0;
  uint64_t first = 0;
  uint64_t count = 0;
};

// Has the firmware try a loader before anything else, with `number` the entry that starts it. One
// that the firmware already tries is left where it is in the order, which someone may have chosen,
// and `added` is false. The entry is written before the order that names it, so a stop between the
// two changes nothing the firmware does. kInvalid for an entry that cannot be written.
SystemCallError addBootEntry(BootVariables &variables, const NewBootEntry &wanted, uint16_t &number,
                             bool &added);
} // namespace desktop::volumes

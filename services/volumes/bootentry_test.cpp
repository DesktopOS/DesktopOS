/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot entry test
 **********************************************************/
#include "bootentry.h"
#include "guidtable.h"

#include <cstdio>
#include <map>

namespace {
using desktop::SystemCallError;
using namespace desktop::volumes;

int Failures = 0;

void expect(bool okay, const char *what) {
  if (!okay) {
    fprintf(stderr, "%s\n", what);
    ++Failures;
  }
}

class Store : public BootVariables {
public:
  SystemCallError readEntry(uint16_t number, std::vector<uint8_t> &into) override {
    auto found = entries.find(number);
    if (found == entries.end()) {
      return SystemCallError::kNotFound;
    }
    into = found->second;
    return SystemCallError::kSuccess;
  }
  SystemCallError readOrder(std::vector<uint8_t> &into) override {
    into = order;
    return order.empty() ? SystemCallError::kNotFound : SystemCallError::kSuccess;
  }
  SystemCallError writeEntry(uint16_t number, const std::vector<uint8_t> &from) override {
    if (from.empty()) {
      entries.erase(number);
    } else {
      entries[number] = from;
    }
    return SystemCallError::kSuccess;
  }
  SystemCallError writeOrder(const std::vector<uint8_t> &from) override {
    if (full) {
      return SystemCallError::kNoMemory;
    }
    order = from;
    return SystemCallError::kSuccess;
  }

  std::map<uint16_t, std::vector<uint8_t>> entries;
  std::vector<uint8_t> order;
  bool full = false;
};

BootLoader loader(const char *unique, const char *path) {
  BootLoader made;
  expect(parseGuid(unique, made.unique), "a GUID did not parse");
  made.path = path;
  return made;
}

constexpr const char *kFirst = "a7aec66d-64a3-4abd-9174-a31e21320bf9";
constexpr const char *kSecond = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b";
constexpr const char *kPath = "\\EFI\\DesktopOS\\BOOTX64.EFI";

// An entry byte by byte, as the UEFI specification lays out an EFI_LOAD_OPTION and the two nodes of
// its device path: for the first partition of a table, at block 2048 and 0x100000 blocks long.
std::vector<uint8_t> reference() {
  std::vector<uint8_t> bytes = {1, 0, 0, 0, 104, 0};
  auto wide = [&](const char *text) {
    for (; *text; ++text) {
      bytes.push_back(static_cast<uint8_t>(*text));
      bytes.push_back(0);
    }
    bytes.insert(bytes.end(), 2, 0);
  };
  wide("DesktopOS");
  bytes.insert(bytes.end(),
               {4,    1,    42,   0,    1,    0,    0,    0,    0,    8,    0,    0,    0,    0,
                0,    0,    0,    0,    0x10, 0,    0,    0,    0,    0,    0x6d, 0xc6, 0xae, 0xa7,
                0xa3, 0x64, 0xbd, 0x4a, 0x91, 0x74, 0xa3, 0x1e, 0x21, 0x32, 0x0b, 0xf9, 2,    2});
  bytes.insert(bytes.end(), {4, 4, 58, 0});
  wide(kPath);
  bytes.insert(bytes.end(), {0x7f, 0xff, 4, 0});
  return bytes;
}
} // namespace

int main() {
  auto ours = loader(kFirst, kPath);
  auto written = writeBootEntry("DesktopOS", ours, 1, 2048, 0x100000);
  expect(written == reference(), "an entry is not laid out as the specification has it");

  BootEntry read;
  expect(readBootEntry(written.data(), written.size(), read) && read.active && read.hasLoader &&
             (read.description == "DesktopOS") && sameLoader(read.loader, ours),
         "an entry did not read back");
  for (size_t size = 0; size < written.size(); ++size) {
    readBootEntry(written.data(), size, read);
  }
  expect(!readBootEntry(written.data(), 8, read), "part of an entry was read as one");
  expect(writeBootEntry("\xff", ours, 1, 2048, 1).empty(),
         "a description that is not UTF-8 was taken");

  expect(sameLoader(ours, loader(kFirst, "efi\\desktopos\\bootx64.efi")),
         "case or a first backslash told two paths apart");
  expect(!sameLoader(ours, loader(kSecond, kPath)) &&
             !sameLoader(ours, loader(kFirst, "\\EFI\\BOOT\\BOOTX64.EFI")),
         "two loaders were taken for one");

  // Another system's entry, one the firmware made for a network card, and a number in the order
  // with no entry. Ours takes the first free number and goes first.
  Store store;
  store.entries[0] =
      writeBootEntry("Linux", loader(kSecond, "\\EFI\\systemd\\systemd-bootx64.efi"), 1, 34, 2);
  store.entries[1] = {1, 0, 0, 0, 4, 0, 'N', 0, 0, 0, 0x7f, 0xff, 4, 0};
  store.order = {1, 0, 0, 0, 9, 0};
  NewBootEntry wanted{
      .description = "DesktopOS", .loader = ours, .partition = 1, .first = 2048, .count = 0x100000};
  uint16_t number = 0xffff;
  auto added = false;
  expect((addBootEntry(store, wanted, number, added) == SystemCallError::kSuccess) && added &&
             (number == 2) && (store.entries[2] == reference()) &&
             (store.order == std::vector<uint8_t>{2, 0, 1, 0, 0, 0, 9, 0}),
         "an entry was not added first");

  std::vector<NumberedEntry> listed;
  expect((listBootEntries(store, listed) == SystemCallError::kSuccess) && (listed.size() == 3) &&
             (listed[0].number == 2) && (listed[1].number == 1) && !listed[1].entry.hasLoader &&
             (listed[1].entry.description == "N") && (listed[2].entry.description == "Linux"),
         "the entries were not listed in order");

  // One already tried stays where it is, and one the order leaves out is put back first under its
  // own number.
  store.order = {0, 0, 2, 0};
  expect((addBootEntry(store, wanted, number, added) == SystemCallError::kSuccess) && !added &&
             (number == 2) && (store.order == std::vector<uint8_t>{0, 0, 2, 0}),
         "an entry that was there was moved or made again");
  store.order = {0, 0};
  expect((addBootEntry(store, wanted, number, added) == SystemCallError::kSuccess) && added &&
             (number == 2) && (store.entries.size() == 3) &&
             (store.order == std::vector<uint8_t>{2, 0, 0, 0}),
         "an entry the order left out was not used again");

  // A firmware with no order yet, and one whose store fills between the two writes.
  Store empty;
  expect((addBootEntry(empty, wanted, number, added) == SystemCallError::kSuccess) && added &&
             (number == 0) && (empty.order == std::vector<uint8_t>{0, 0}),
         "the first entry was not added");
  Store full;
  full.full = true;
  expect((addBootEntry(full, wanted, number, added) == SystemCallError::kNoMemory) && !added &&
             full.entries.empty(),
         "an entry the order could not name was left behind");

  if (!Failures) {
    printf("The boot entries are right.\n");
  }
  return Failures ? 1 : 0;
}

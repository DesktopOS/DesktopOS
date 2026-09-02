/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Service manifests
 *   Desktop Loader
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace loader {

// One program and the services it provides, as a package manifest declares them.
//
//     {
//       "program": "VirtioBlock",
//       "services": ["driver.virtio-block"],
//       "system": ["contiguous-memory", "interrupts"],
//       "devices": ["dt:virtio,mmio", "pci:1af4:1001"],
//       "class": "block"
//     }
//
// `program` is one logical name rather than a path. The Loader resolves it directly within
// /Desktop/Services, so what can be started is still what was packed at build time without making
// archive layout part of a service declaration.
//
// Declared rather than registered, which is the point of the arrangement. What services exist is
// known before any of them runs, so the Loader can start one because somebody asked for it rather
// than having to have been told about it first -- and so that permissions and whatever else a
// service needs said about it have somewhere to be said that is not code.
struct Declaration {
  static constexpr size_t kDefaultDmaSize = 256 * 1024;
  static constexpr size_t kMaximumDmaSize = 4 * 1024 * 1024;

  std::string program;
  std::vector<std::string> services;
  desktop::SystemRights system = desktop::SystemRights::kNone;

  // The device identifiers this program drives, as <desktop/device_table.h> spells them, and the
  // class of device it presents once it has one. Both empty for a program that is not a driver.
  //
  // Read by the Device Manager rather than by the Loader, which is why they are declared in the one
  // manifest rather than in a second file: what a program may do belongs in one place, and the two
  // readers each take the keys they care about. Both have to know every key, because a key nobody
  // recognises is refused by name and that rule is worth more than the duplication.
  std::vector<std::string> devices;
  std::string deviceClass;

  // The file system formats this program can read, and empty for a program that reads none.
  //
  // Read by the namespace rather than by the Loader, for the reason `devices` is read by the Device
  // Manager: what a program may do belongs in one manifest, and each reader takes the keys it cares
  // about. What the names are for is saying so in a log -- which format claimed a volume -- because
  // the matching itself is done by asking each of them, not by comparing a name to anything. A
  // volume says what it is in its first block and nowhere else.
  std::vector<std::string> filesystems;

  // Whether this program may say what is on the bus it drives. Only a bus driver can see its own
  // children -- nothing outside a PCI driver can read configuration space -- so publishing is the
  // one thing a driver tells the Device Manager rather than the other way round, and what it
  // publishes decides which physical addresses are minted into a pageset for somebody else. That
  // makes it authority, and authority is declared.
  bool bus = false;

  // The contiguous DMA pool minted for each device this driver takes. Zero is a driver which
  // reaches hardware only through another driver (a USB class driver, for example). Kept in the
  // manifest so that a compromised driver cannot turn the Device Manager into an unbounded
  // contiguous-memory allocator.
  size_t dmaSize = kDefaultDmaSize;

  bool operator==(const Declaration &) const = default;
};

// Reads one manifest. False, with `error` saying why, if it is not one.
//
// The text is a bounded payload. Boot archive entries and files mapped from the system volume use
// the same parser without either representation having to append a terminator.
//
// A key the manifest does not define is an error rather than something skipped. A misspelled
// attribute that is quietly ignored is a service running with a default nobody chose, and the whole
// reason for declaring this rather than writing it is that what a service may do should be visible.
bool parseManifest(std::string_view text, Declaration &declaration, std::string &error);

// Adds a parsed declaration to the set the Loader will use. A program has one declaration and a
// service name has one provider; refusing conflicts makes a program's authority independent of
// which of its names was opened first. False leaves `declarations` unchanged and describes the
// conflict in `error`.
bool addDeclaration(Declaration declaration, std::vector<Declaration> &declarations,
                    std::string &error);
} // namespace loader

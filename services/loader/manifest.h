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

// Package manifest declaration. program is a logical name under /Desktop/Services.
// Services, device matches and startup grants are declared before launch so the Loader
// can demand-start providers. See the parser below for accepted keys.
struct Declaration {
  static constexpr size_t kDefaultDmaSize = 256 * 1024;
  static constexpr size_t kMaximumDmaSize = 4 * 1024 * 1024;

  std::string program;
  std::vector<std::string> services;
  desktop::SystemRights system = desktop::SystemRights::kNone;

  // The device identifiers this program drives, as <desktop/device_table.h> spells them, and the
  // device class it presents. Both empty for a program that is not a driver.
  //
  // Read by the Device Manager rather than the Loader. They are in the same manifest because a
  // program's permissions belong in one place and each reader takes the keys it needs. Both readers
  // must know every key, since an unrecognized key is rejected by name, which is worth the
  // duplication.
  std::vector<std::string> devices;
  std::string deviceClass;

  // The file system formats this program can read, empty for one that reads none.
  //
  // Read by the namespace rather than the Loader, like `devices`. The names are only for logging
  // which format claimed a volume: matching is done by asking each format, not by comparing names,
  // since a volume identifies itself only in its first block.
  std::vector<std::string> filesystems;

  // Whether this driver may publish devices on its bus. Only a bus driver can see its children
  // (nothing outside a PCI driver can read configuration space), so publishing is the one thing a
  // driver tells the Device Manager, and what it publishes decides which physical addresses are
  // mapped into pagesets for others. That makes it an authority, and authorities are declared.
  bool bus = false;

  // The contiguous DMA pool size created for each device this driver takes. Zero for a driver that
  // reaches hardware only through another driver (a USB class driver, for example). Declared in the
  // manifest so a compromised driver cannot make the Device Manager allocate unbounded contiguous
  // memory.
  size_t dmaSize = kDefaultDmaSize;

  // Whether the Loader starts this service once the system volume is mounted and drivers have been
  // offered their devices, rather than when something first opens one of its names. For services
  // whose work does not wait for a caller, such as acquiring network addresses.
  bool startAtBoot = false;

  bool operator==(const Declaration &) const = default;
};

// Parses one manifest. False, with `error` set to the reason, if it is invalid.
//
// The text is a bounded payload, so boot archive entries and files mapped from the system volume
// use the same parser without appending a terminator.
//
// An undefined key is an error rather than ignored: a misspelled attribute that is silently skipped
// leaves a service running with an unchosen default, and the point of declaring permissions is that
// they are visible.
bool parseManifest(std::string_view text, Declaration &declaration, std::string &error);

// Adds a parsed declaration to the set the Loader will use. A program has one declaration and a
// service name has one provider; refusing conflicts makes a program's authority independent of
// which of its names was opened first. False leaves `declarations` unchanged and describes the
// conflict in `error`.
bool addDeclaration(Declaration declaration, std::vector<Declaration> &declarations,
                    std::string &error);
} // namespace loader

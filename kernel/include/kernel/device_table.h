/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Device table
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/device_table.h>
#include <kernel/pageset.h>
#include <string>
#include <vector>

namespace desktop::kernel {

// The device table, kept as a pageset so user space can read what the kernel found. Machine startup
// builds it once there is a heap and an enumerator has results; it is never released, since there
// is no second copy.
//
// Null on machines whose startup does not build one, which is reported as kNotFound rather than as
// an empty table, so a program can distinguish "not provided" from "no devices".
extern PagesetRef DeviceTablePageset;

// One device, as an enumerator collects it.
//
// Filled in field by field rather than constructed, because both enumerators discover a device that
// way: devicetree nodes and ACPI devices arrive as properties in whatever order the firmware wrote
// them, and the description is only complete when the node closes.
//
// Identifiers go in most specific first. Nothing sorts them: both firmware formats already order
// them that way, and the kernel has no basis for any other ranking.
struct DeviceTableEntry {
  uint32_t parent = DeviceTable::kNoNode;
  std::string name;
  std::vector<std::string> identifiers;
  std::vector<DeviceRegister> registers;
  std::vector<DeviceInterrupt> interrupts;
  std::vector<DevicePort> ports;
  FramebufferLayout framebuffer{};

  void identifier(std::string_view value) { identifiers.emplace_back(value); }
  void reg(uint64_t address, uint64_t size, uint64_t busAddress = 0) {
    registers.push_back({address, size, busAddress ? busAddress : address});
  }
  void interrupt(uint32_t number, uint32_t flags) { interrupts.push_back({number, flags}); }
  void port(uint32_t base, uint32_t count) { ports.push_back({base, count}); }

  void clear() {
    parent = DeviceTable::kNoNode;
    name.clear();
    identifiers.clear();
    registers.clear();
    interrupts.clear();
    ports.clear();
    framebuffer = {};
  }

  // Only devices a driver could match are recorded. A node with no identifiers is a container the
  // firmware used to organize its description, which no driver can claim.
  bool describesDevice() const { return !identifiers.empty(); }
};

// Collects devices on the kernel heap and writes the table out once.
//
// Heap storage rather than a fixed buffer, since the table's size is unknown until enumeration
// finishes, and any fixed cap would either waste memory or drop a machine's last devices.
class DeviceTableBuilder {
public:
  // Returns the device's index, which children use to name their parent.
  uint32_t add(const DeviceTableEntry &device);

  // Adds a disk image the boot loader left in memory, which drivers/ramdisk serves as a block
  // device from the pages its one register window names. They must be marked as a device's
  // (markDevicePages).
  void addRamDisk(unsigned number, uint64_t address, uint64_t size);

  size_t count() const { return devices_.size(); }

  // Writes the table into its own pages and installs it as DeviceTablePageset. Returns false if
  // there is no memory, which is reported rather than fatal: a machine without a device table boots
  // without drivers, and reporting that is more useful than a panic.
  bool build();

private:
  std::vector<DeviceTableEntry> devices_;
};
} // namespace desktop::kernel

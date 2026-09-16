/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// The table, kept as a pageset so that user space can read what the kernel found. Machine-specific
// startup fills this in once there is a heap to build it with and an enumerator has something to
// say; nothing releases it, because there is no second copy to hand out later.
//
// Null on a machine whose startup has not been taught to build one, which is answered as kNotFound
// rather than as an empty table: a program that asks and is told nothing is a program that can say
// so, where one handed a table with no devices in it cannot tell that apart from a machine that
// has none.
extern PagesetRef DeviceTablePageset;

// One device, as an enumerator accumulates it.
//
// Filled rather than constructed, because that is how both enumerators find one: a devicetree node
// and an ACPI device both arrive as properties in whatever order the firmware wrote them, and the
// answer to what the device is is not complete until the node closes.
//
// Identifiers go in most specific first. Nothing here sorts them -- both firmware descriptions
// already order them that way, and inventing an order would be inventing a specificity ranking the
// kernel has no way to know.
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

  // A device worth writing down is one something could match. A node with no identifiers is a
  // container the firmware used to organise its own description, and putting it in the table would
  // be putting a thing no driver can ever claim in front of every driver that looks.
  bool describesDevice() const { return !identifiers.empty(); }
};

// Collects devices on the kernel heap and writes the blob out once.
//
// Two passes over the heap rather than one over a fixed buffer, because nothing knows how large the
// table is until the enumerator has finished and a cap chosen in advance is either wasteful or the
// reason a machine's last few devices are missing.
class DeviceTableBuilder {
public:
  // The index the device was given, which is what a child names as its parent.
  uint32_t add(const DeviceTableEntry &device);

  size_t count() const { return devices_.size(); }

  // Writes the table into pages of its own and installs it as DeviceTablePageset. False when there
  // is no memory for it, which is reported rather than fatal: a machine that boots without a device
  // table boots without drivers, and saying so is more use than a panic.
  bool build();

private:
  std::vector<DeviceTableEntry> devices_;
};
} // namespace desktop::kernel

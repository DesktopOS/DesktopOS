/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the devicetree says of devices
 *   Desktop Devicetree Service
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/devicetree.h>
#include <optional>
#include <string>
#include <vector>

// The questions the service answers, on the reader the kernel shares. A node is named by its path.
// Kept apart from the service so it can be tested on the build machine.
namespace desktop::devicetree {
struct Window {
  uint64_t address = 0;
  uint64_t size = 0;

  // What the devices behind a bus call the address. The same, except for a PCI host's windows.
  uint64_t busAddress = 0;
};

// A part of the machine that serves one device alone and is described by a node of its own, such as
// the mailbox a coprocessor is spoken to through: where its registers, which follow one another,
// and its interrupt are among that device's.
struct Companion {
  // The property that names it, the device's or that of a part of the device, and its own path.
  std::string property;
  std::string path;
  uint32_t registers = 0;
  uint32_t registerCount = 0;
  std::optional<uint32_t> interrupt;
};

// Memory the boot loader set aside for a device: what its node calls it, and where it is among the
// device's registers.
struct Memory {
  std::string name;
  uint32_t registers = 0;
};

// A device, whose registers and interrupts are its own first and then those of its companions, and
// whose registers end with the memory set aside for it.
// `interrupt` is the first of its own, which its driver is bound with, and `moreInterrupts` those
// the driver asks for, counted from 1.
struct Description {
  std::string path;
  std::vector<std::string> identifiers;
  std::vector<Window> registers;
  std::optional<DevicetreeInterrupt> interrupt;
  std::vector<DevicetreeInterrupt> moreInterrupts;
  std::vector<Companion> companions;
  std::vector<Memory> memory;
};

struct Pin {
  std::string controller;
  uint16_t pin = 0;

  // The cells after the pin's number, whose meaning is the property's: a function, or flags.
  uint32_t flags = 0;
};

struct Child {
  std::string path;
  std::vector<std::string> identifiers;
  uint32_t address = 0;
};

// The register that turns a power domain on, and what to call it. One that is clocked from outside
// the chip's own clocks is on, but without its clock, until whatever drives that does.
struct PowerDomain {
  uint64_t address = 0;
  std::string label;
  bool externallyClocked = false;
};

// A value in the power chip of a Mac: the registers of the bus the chip is on, the chip's place on
// it, and the value's first byte in the chip and its bits from there, which are whole bytes, least
// significant first, or some of one byte's.
struct ChipValue {
  uint64_t bus = 0;
  uint8_t chip = 0;
  uint16_t address = 0;
  uint8_t shift = 0;
  uint8_t bits = 0;
};

class Tree {
public:
  // `fdt` is a whole blob, which stays where it is.
  explicit Tree(const FdtHeader *fdt) : fdt_(fdt) {}

  // Every device whose registers a processor reaches, in the tree's order. Left out are those the
  // kernel or the service has itself, those that are another's companions, and those nothing may
  // drive.
  std::vector<Description> devices() const;

  // The companion of the device at `path` that its property `property` names.
  std::optional<Companion> companion(const std::string &path, const char *property) const;

  // Where the memory that the device at `path` calls `name` is among its registers.
  std::optional<uint32_t> memory(const std::string &path, const char *name) const;

  // The paths of the devices nothing may drive that the tree has, for the log.
  std::vector<std::string> withheldDevices() const;

  // A property's bytes, or nothing if the node does not have it.
  std::optional<std::vector<uint8_t>> property(const std::string &path, const char *name) const;

  // The power domains a node, its companions and the IOMMUs in front of them need, in the order to
  // turn them on: each after the ones it depends on. Nothing if one is of a kind the service does
  // not drive.
  std::optional<std::vector<PowerDomain>> powerDomains(const std::string &path) const;

  // The power domains whose registers reset a node (`resets`). Nothing if it names none, or one of
  // a kind the service does not drive.
  std::optional<std::vector<PowerDomain>> resets(const std::string &path) const;

  // Entry `index` of a property listing pins as a controller and a specifier of two cells.
  std::optional<Pin> pin(const std::string &path, const char *property, uint32_t index) const;

  // The functions of the node's default pin state, with each pin's function as its flags.
  std::vector<Pin> pinFunctions(const std::string &path) const;

  // The node's first interrupt if it goes to a GPIO controller, with its trigger as the flags.
  std::optional<Pin> pinInterrupt(const std::string &path) const;

  // The value in the power chip that the node calls `name` (`nvmem-cell-names`). Which of them may
  // be used is up to powerchip.h.
  std::optional<ChipValue> chipValue(const std::string &path, const char *name) const;

  // The device at the other end of what port `port` of a node's graph is connected to (`ports`):
  // the nearest node around that end that has an address and identifiers.
  std::optional<std::string> connected(const std::string &path, uint32_t port) const;

  // The root's identifiers.
  std::vector<std::string> machine() const;

  std::optional<uint32_t> clock(const std::string &path, uint32_t index) const;
  std::vector<Child> children(const std::string &path) const;

private:
  Description describe(const DevicetreeNode &node) const;

  const FdtHeader *fdt_;
};
} // namespace desktop::devicetree

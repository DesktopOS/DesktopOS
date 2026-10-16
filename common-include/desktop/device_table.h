/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Device table
 *   Desktop Shared Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/framebuffer.h>
#include <string_view>

namespace desktop {

// Normalized firmware devices, built at boot and exposed read-only by pagesetDeviceTable.
// Dynamic bus publication is handled separately by Device Manager.
// Sections are eight-byte aligned and use native little-endian fields. Stored header/node
// sizes allow readers to step over extended records. Sections contain nodes, register ranges,
// interrupt descriptions, I/O port ranges and NUL-terminated strings referenced by section-relative
// offsets.

// Why a blob could not be read as a device table. The reader applies no failure policy: the kernel,
// which builds the table, can fail loudly, while a program can report it and continue without
// devices.
enum class DeviceTableStatus {
  kSuccess,
  kTruncated,
  kInvalidMagic,
  kUnsupportedVersion,
  kInvalidHeader,
  kInvalidNode,
  kInvalidStrings,
};

const char *deviceTableStatusMessage(DeviceTableStatus status);

// One register window as the firmware described it: a physical address, as Platform.mmio and
// pagesetCreatePhysical take.
struct DeviceRegister {
  uint64_t address;
  uint64_t size;
  // The address a child of a translating bus uses for this register. The same as `address` for an
  // ordinary MMIO window; different for a PCI host bridge range.
  uint64_t busAddress;
};

// One interrupt, as the controller's number rather than the firmware's. Devicetree numbers shared
// interrupts relative to their range and ACPI uses global system interrupts; both are converted
// where read, so nothing downstream needs to know the source.
struct DeviceInterrupt {
  uint32_t number;
  uint32_t flags;
};

// DeviceInterrupt::flags. Each describes a deviation from the common case, so a description with
// neither produces zero.
inline constexpr uint32_t kInterruptLevel = 1u << 0;
inline constexpr uint32_t kInterruptActiveLow = 1u << 1;

// A range of I/O ports a device decodes, on machines with an I/O space. Separate from
// DeviceRegister because ports are reached with different instructions and granted differently: a
// register window becomes a mappable pageset, a port range becomes permission to use `in` and
// `out`. Never produced on aarch64.
struct DevicePort {
  uint32_t base;
  uint32_t count;
};

// A validated view of a table. Owns and allocates no memory: names and identifiers are the blob's
// bytes, and registers, interrupts and ports point into its arrays.
class DeviceTable {
public:
  // Parent value for nodes without one. The tree is flat on both machines today (every device is
  // under the root), but bus drivers publishing children will need to record parents.
  static constexpr uint32_t kNoNode = 0xffffffff;

  // Namespaced device identifiers, in matching order. Examples:
  //   dt:virtio,mmio       devicetree compatible
  //   acpi:PNP0501         ACPI _HID or _CID
  //   pci:1af4:1001        PCI vendor/device
  //   pci-class:01:80:00   PCI class/subclass/interface
  class IdentifierIterator {
  public:
    std::string_view operator*() const;
    IdentifierIterator &operator++();
    bool operator==(const IdentifierIterator &other) const { return entry_ == other.entry_; }

  private:
    friend class DeviceTable;
    explicit IdentifierIterator(const char *entry) : entry_(entry) {}

    // Null marks the end rather than a pointer to the terminating NUL, so a node with no
    // identifiers gives an empty range without a special case.
    const char *entry_ = nullptr;
  };

  class IdentifierRange {
  public:
    IdentifierRange() = default;

    IdentifierIterator begin() const;
    IdentifierIterator end() const { return IdentifierIterator(nullptr); }
    bool contains(std::string_view identifier) const;

  private:
    friend class DeviceTable;
    explicit IdentifierRange(const char *list) : list_(list) {}

    // NUL-separated and double-NUL-terminated: one byte of overhead for a list with no stored
    // length.
    const char *list_ = nullptr;
  };

  struct Node {
    uint32_t index = kNoNode;
    uint32_t parent = kNoNode;

    // The firmware's name (a devicetree node name or ACPI path), for identifying the device in
    // messages; not used for matching.
    std::string_view name;

    IdentifierRange identifiers;

    const DeviceRegister *registers = nullptr;
    uint32_t registerCount = 0;
    const DeviceInterrupt *interrupts = nullptr;
    uint32_t interruptCount = 0;
    const DevicePort *ports = nullptr;
    uint32_t portCount = 0;
    FramebufferLayout framebuffer{};
  };

  class Iterator {
  public:
    Node operator*() const;
    Iterator &operator++();
    bool operator==(const Iterator &other) const { return index_ == other.index_; }

  private:
    friend class DeviceTable;
    Iterator(const DeviceTable *table, uint32_t index) : table_(table), index_(index) {}

    const DeviceTable *table_;
    uint32_t index_;
  };

  DeviceTable() = default;
  DeviceTable(const void *base, size_t size);

  bool valid() const { return status_ == DeviceTableStatus::kSuccess; }
  explicit operator bool() const { return valid(); }
  DeviceTableStatus status() const { return status_; }

  Iterator begin() const { return Iterator(this, 0); }
  Iterator end() const { return Iterator(this, count_); }
  uint32_t count() const { return count_; }

  Node node(uint32_t index) const;

  // The first node with `identifier`, in table order. For callers wanting the one console or
  // interrupt controller; driver matching is the Device Manager's own loop.
  bool find(std::string_view identifier, Node &node) const;

private:
  const uint8_t *base_ = nullptr;
  const uint8_t *nodes_ = nullptr;
  const DeviceRegister *registers_ = nullptr;
  const DeviceInterrupt *interrupts_ = nullptr;
  const DevicePort *ports_ = nullptr;
  const char *strings_ = nullptr;
  uint32_t count_ = 0;
  uint32_t nodeSize_ = 0;
  uint32_t registerCount_ = 0;
  uint32_t interruptCount_ = 0;
  uint32_t portCount_ = 0;
  uint32_t stringsSize_ = 0;
  DeviceTableStatus status_ = DeviceTableStatus::kTruncated;
};
} // namespace desktop

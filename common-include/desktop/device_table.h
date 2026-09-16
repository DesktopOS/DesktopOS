/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// Why a blob could not be read as a device table. The reader has no failure policy of its own: the
// kernel builds this and can fail loudly, while a program that is handed one can report it and go
// on doing whatever it does without devices.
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

// One window of a device's registers, as the firmware described it. A physical address, which is
// what Platform.mmio is asked for and what pagesetCreatePhysical takes.
struct DeviceRegister {
  uint64_t address;
  uint64_t size;
  // The address a child of a translating bus writes into its own register. It is the same as
  // address for an ordinary MMIO window and differs for a PCI host bridge range.
  uint64_t busAddress;
};

// One interrupt of a device, as the number the machine's controller uses rather than the number the
// firmware wrote. A devicetree names a shared interrupt relative to the base of its own range and
// ACPI names a global system interrupt; both are turned into the controller's number where they are
// read, so that nothing downstream has to know which one it came from.
struct DeviceInterrupt {
  uint32_t number;
  uint32_t flags;
};

// DeviceInterrupt::flags. Both are stated as the deviation from what is overwhelmingly the common
// case, so that a firmware description carrying neither produces zero.
inline constexpr uint32_t kInterruptLevel = 1u << 0;
inline constexpr uint32_t kInterruptActiveLow = 1u << 1;

// One run of I/O ports a device decodes, on a machine that has an I/O space at all. Separate from
// DeviceRegister because the two are reached by different instructions and handed over in different
// ways: a register window becomes a pageset somebody maps, and a port range becomes permission to
// execute `in` and `out` against those numbers. Nothing on aarch64 produces one.
struct DevicePort {
  uint32_t base;
  uint32_t count;
};

// A validated view of the table. It owns no memory and allocates none: a node's name and
// identifiers are the blob's own bytes, and its registers, interrupts and ports point into the
// blob's arrays.
class DeviceTable {
public:
  // What a node's parent says when there is none. The tree is flat on both machines today -- every
  // device hangs off the root -- but a bus driver that publishes its children will want to say
  // whose they are, and a parent that has to be added later is a parent nothing recorded.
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

    // Null is the end, rather than a pointer at the terminating NUL, so that a range built over a
    // node with no identifiers at all compares equal to its own end without a special case.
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

    // NUL separated and double-NUL terminated, which is one byte of overhead for a list whose
    // length is not stored anywhere.
    const char *list_ = nullptr;
  };

  struct Node {
    uint32_t index = kNoNode;
    uint32_t parent = kNoNode;

    // What the firmware called it. A devicetree node name or an ACPI path, kept for the sake of
    // saying which device something is about and meaning nothing to a match.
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

  // The first node claiming `identifier`, in table order. Enough for a caller that wants the one
  // console or the one interrupt controller; matching every driver against every device is the
  // Device Manager's own loop and does not go through here.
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

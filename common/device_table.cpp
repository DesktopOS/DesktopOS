/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Device table reader
 *   Desktop Shared Component
 **********************************************************/
#include <desktop/device_table.h>

#include <cstring>

namespace desktop {
namespace {
constexpr char kMagic[8] = {'D', 'T', 'O', 'P', 'D', 'E', 'V', 'S'};
constexpr uint32_t kVersion = 2;

struct Header {
  char magic[8];
  uint32_t version;
  uint32_t headerSize;
  uint32_t nodeSize;
  uint32_t nodeCount;
  uint32_t nodesOffset;
  uint32_t registerCount;
  uint32_t registersOffset;
  uint32_t interruptCount;
  uint32_t interruptsOffset;
  uint32_t portCount;
  uint32_t portsOffset;
  uint32_t stringsOffset;
  uint32_t stringsSize;
  uint32_t tableSize;
} __attribute__((packed, aligned(8)));

struct WireNode {
  uint32_t parent;
  uint32_t name;
  uint32_t identifiers;
  uint32_t reserved;
  uint32_t registerFirst;
  uint32_t registerCount;
  uint32_t interruptFirst;
  uint32_t interruptCount;
  uint32_t portFirst;
  uint32_t portCount;
} __attribute__((packed, aligned(8)));

static_assert(sizeof(Header) == 64);
static_assert(sizeof(WireNode) == 40);
static_assert(sizeof(DeviceRegister) == 24);
static_assert(sizeof(DeviceInterrupt) == 8);
static_assert(sizeof(DevicePort) == 8);

// A section is `count` items of `size` starting at `offset`. Everything below is checked against
// the blob's own extent, so a table that says it is larger than the memory holding it is refused
// rather than read.
bool fits(uint32_t offset, uint64_t bytes, size_t size, uint32_t alignment) {
  return !(offset & (alignment - 1)) && (offset <= size) && (bytes <= size - offset);
}
} // namespace

const char *deviceTableStatusMessage(DeviceTableStatus status) {
  switch (status) {
  case DeviceTableStatus::kSuccess:
    return "the device table is valid";
  case DeviceTableStatus::kTruncated:
    return "the device table is truncated";
  case DeviceTableStatus::kInvalidMagic:
    return "the device table has the wrong magic";
  case DeviceTableStatus::kUnsupportedVersion:
    return "the device table version is not supported";
  case DeviceTableStatus::kInvalidHeader:
    return "the device table header does not describe the blob holding it";
  case DeviceTableStatus::kInvalidNode:
    return "the device table has a node naming something outside it";
  case DeviceTableStatus::kInvalidStrings:
    return "the device table's strings are not terminated";
  }

  return "the device table is not valid";
}

std::string_view DeviceTable::IdentifierIterator::operator*() const {
  return std::string_view(entry_);
}

DeviceTable::IdentifierIterator &DeviceTable::IdentifierIterator::operator++() {
  entry_ += strlen(entry_) + 1;

  // The double NUL that ends the list, which the builder guarantees exists within the string
  // section whatever a node names.
  if (!*entry_) {
    entry_ = nullptr;
  }

  return *this;
}

DeviceTable::IdentifierIterator DeviceTable::IdentifierRange::begin() const {
  if (!list_ || !*list_) {
    return IdentifierIterator(nullptr);
  }

  return IdentifierIterator(list_);
}

bool DeviceTable::IdentifierRange::contains(std::string_view identifier) const {
  for (auto candidate : *this) {
    if (candidate == identifier) {
      return true;
    }
  }

  return false;
}

// Validated once, here, so that everything below can read the blob without asking again. A table
// that does not pass leaves every accessor answering nothing rather than reading memory it was
// told about but cannot trust.
DeviceTable::DeviceTable(const void *base, size_t size) {
  if (!base || (size < sizeof(Header))) {
    return;
  }

  auto bytes = static_cast<const uint8_t *>(base);
  Header header;
  memcpy(&header, bytes, sizeof(header));

  if (memcmp(header.magic, kMagic, sizeof(kMagic)) != 0) {
    status_ = DeviceTableStatus::kInvalidMagic;
    return;
  }

  if (header.version != kVersion) {
    status_ = DeviceTableStatus::kUnsupportedVersion;
    return;
  }

  status_ = DeviceTableStatus::kInvalidHeader;

  if ((header.headerSize < sizeof(Header)) || (header.nodeSize < sizeof(WireNode)) ||
      (header.tableSize > size)) {
    return;
  }

  // Against tableSize rather than against the memory handed in: the pageset is rounded up to whole
  // pages, and the padding at its end is not part of the table.
  auto extent = header.tableSize;
  if (!fits(header.nodesOffset, uint64_t{header.nodeCount} * header.nodeSize, extent, 8) ||
      !fits(header.registersOffset, uint64_t{header.registerCount} * sizeof(DeviceRegister), extent,
            8) ||
      !fits(header.interruptsOffset, uint64_t{header.interruptCount} * sizeof(DeviceInterrupt),
            extent, 8) ||
      !fits(header.portsOffset, uint64_t{header.portCount} * sizeof(DevicePort), extent, 8) ||
      !fits(header.stringsOffset, header.stringsSize, extent, 8)) {
    return;
  }

  auto strings = reinterpret_cast<const char *>(bytes + header.stringsOffset);

  // Two, because a name walk stops at the first NUL and an identifier walk stops at two of them.
  // Guaranteeing both here is what lets every read below run without a bound.
  if ((header.stringsSize < 2) || strings[header.stringsSize - 1] ||
      strings[header.stringsSize - 2]) {
    status_ = DeviceTableStatus::kInvalidStrings;
    return;
  }

  auto nodes = bytes + header.nodesOffset;
  for (uint32_t index = 0; index < header.nodeCount; ++index) {
    WireNode node;
    memcpy(&node, nodes + uint64_t{index} * header.nodeSize, sizeof(node));

    if ((node.parent != kNoNode) && (node.parent >= header.nodeCount)) {
      status_ = DeviceTableStatus::kInvalidNode;
      return;
    }

    if ((node.name >= header.stringsSize) || (node.identifiers >= header.stringsSize)) {
      status_ = DeviceTableStatus::kInvalidNode;
      return;
    }

    if ((uint64_t{node.registerFirst} + node.registerCount > header.registerCount) ||
        (uint64_t{node.interruptFirst} + node.interruptCount > header.interruptCount) ||
        (uint64_t{node.portFirst} + node.portCount > header.portCount)) {
      status_ = DeviceTableStatus::kInvalidNode;
      return;
    }
  }

  base_ = bytes;
  nodes_ = nodes;
  registers_ = reinterpret_cast<const DeviceRegister *>(bytes + header.registersOffset);
  interrupts_ = reinterpret_cast<const DeviceInterrupt *>(bytes + header.interruptsOffset);
  ports_ = reinterpret_cast<const DevicePort *>(bytes + header.portsOffset);
  strings_ = strings;
  count_ = header.nodeCount;
  nodeSize_ = header.nodeSize;
  registerCount_ = header.registerCount;
  interruptCount_ = header.interruptCount;
  portCount_ = header.portCount;
  stringsSize_ = header.stringsSize;
  status_ = DeviceTableStatus::kSuccess;
}

DeviceTable::Node DeviceTable::node(uint32_t index) const {
  Node result;
  if (!valid() || (index >= count_)) {
    return result;
  }

  WireNode wire;
  memcpy(&wire, nodes_ + uint64_t{index} * nodeSize_, sizeof(wire));

  if (nodeSize_ >= sizeof(WireNode) + sizeof(FramebufferLayout)) {
    memcpy(&result.framebuffer, nodes_ + uint64_t{index} * nodeSize_ + sizeof(WireNode),
           sizeof(FramebufferLayout));
  }

  result.index = index;
  result.parent = wire.parent;
  result.name = std::string_view(strings_ + wire.name);
  result.identifiers = IdentifierRange(strings_ + wire.identifiers);
  result.registers = registers_ + wire.registerFirst;
  result.registerCount = wire.registerCount;
  result.interrupts = interrupts_ + wire.interruptFirst;
  result.interruptCount = wire.interruptCount;
  result.ports = ports_ + wire.portFirst;
  result.portCount = wire.portCount;
  return result;
}

bool DeviceTable::find(std::string_view identifier, Node &node) const {
  for (auto candidate : *this) {
    if (candidate.identifiers.contains(identifier)) {
      node = candidate;
      return true;
    }
  }

  return false;
}

DeviceTable::Node DeviceTable::Iterator::operator*() const { return table_->node(index_); }

DeviceTable::Iterator &DeviceTable::Iterator::operator++() {
  ++index_;
  return *this;
}
} // namespace desktop

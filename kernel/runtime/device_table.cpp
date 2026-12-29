/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Device table builder
 *   Desktop Kernel Core Component
 **********************************************************/
#include <cstring>
#include <kernel/debug.h>
#include <kernel/device_table.h>
#include <kernel/memory.h>
#include <kernel/runtime.h>
#include <map>

namespace desktop::kernel {

PagesetRef DeviceTablePageset;

namespace {
constexpr char kMagic[8] = {'D', 'T', 'O', 'P', 'D', 'E', 'V', 'S'};
constexpr uint32_t kVersion = 2;

// The reader in common/device_table.cpp accepts the base node prefix and reads the optional
// framebuffer extension when nodeSize includes it. Sections stay eight-byte aligned.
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
} Packed(8);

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
  FramebufferLayout framebuffer;
} Packed(8);

static_assert(sizeof(Header) == 64);
static_assert(sizeof(WireNode) == 72);

// The strings section, built from whole runs.
//
// Names end at the first NUL and identifier lists at two, so neither can be assembled from pieces
// shared with another. Whole runs are interned instead, which pays off on the virt board: 32
// virtio-mmio slots with identical identifier lists.
class Strings {
public:
  Strings() {
    // Offset zero reads as both an empty name and an empty identifier list, so a device with
    // neither refers here.
    text_.push_back('\0');
    text_.push_back('\0');
  }

  uint32_t name(const std::string &value) {
    if (value.empty()) {
      return 0;
    }

    return add(value + '\0');
  }

  uint32_t identifiers(const std::vector<std::string> &values) {
    if (values.empty()) {
      return 0;
    }

    std::string run;
    for (const auto &value : values) {
      run += value;
      run += '\0';
    }

    run += '\0';
    return add(run);
  }

  // One more NUL at the end, so the section's last two bytes are zero regardless of the last run.
  // The reader checks this and then reads without bounds.
  std::vector<char> finish() {
    text_.push_back('\0');
    return std::move(text_);
  }

private:
  uint32_t add(const std::string &run) {
    auto existing = interned_.find(run);
    if (existing != interned_.end()) {
      return existing->second;
    }

    auto offset = static_cast<uint32_t>(text_.size());
    text_.insert(text_.end(), run.begin(), run.end());
    interned_.emplace(run, offset);
    return offset;
  }

  std::vector<char> text_;
  std::map<std::string, uint32_t> interned_;
};
} // namespace

void DeviceTableBuilder::addRamDisk(unsigned number, uint64_t address, uint64_t size) {
  DeviceTableEntry disk;
  disk.name = "ramdisk" + std::to_string(number);
  disk.identifier("firmware:ramdisk");
  disk.reg(address, size);
  add(disk);
}

uint32_t DeviceTableBuilder::add(const DeviceTableEntry &device) {
  auto index = static_cast<uint32_t>(devices_.size());
  devices_.push_back(device);
  return index;
}

bool DeviceTableBuilder::build() {
  Strings strings;
  std::vector<WireNode> nodes;
  std::vector<DeviceRegister> registers;
  std::vector<DeviceInterrupt> interrupts;
  std::vector<DevicePort> ports;
  nodes.reserve(devices_.size());

  for (const auto &device : devices_) {
    WireNode node = {};
    node.parent = device.parent;
    node.framebuffer = device.framebuffer;
    node.name = strings.name(device.name);
    node.identifiers = strings.identifiers(device.identifiers);
    node.registerFirst = static_cast<uint32_t>(registers.size());
    node.registerCount = static_cast<uint32_t>(device.registers.size());
    node.interruptFirst = static_cast<uint32_t>(interrupts.size());
    node.interruptCount = static_cast<uint32_t>(device.interrupts.size());
    node.portFirst = static_cast<uint32_t>(ports.size());
    node.portCount = static_cast<uint32_t>(device.ports.size());

    registers.insert(registers.end(), device.registers.begin(), device.registers.end());
    interrupts.insert(interrupts.end(), device.interrupts.begin(), device.interrupts.end());
    ports.insert(ports.end(), device.ports.begin(), device.ports.end());
    nodes.push_back(node);
  }

  auto text = strings.finish();

  Header header = {};
  memcpy(header.magic, kMagic, sizeof(kMagic));
  header.version = kVersion;
  header.headerSize = sizeof(Header);
  header.nodeSize = sizeof(WireNode);
  header.nodeCount = static_cast<uint32_t>(nodes.size());
  header.nodesOffset = sizeof(Header);
  header.registerCount = static_cast<uint32_t>(registers.size());
  header.registersOffset = header.nodesOffset + header.nodeCount * header.nodeSize;
  header.interruptCount = static_cast<uint32_t>(interrupts.size());
  header.interruptsOffset =
      header.registersOffset + header.registerCount * uint32_t{sizeof(DeviceRegister)};
  header.portCount = static_cast<uint32_t>(ports.size());
  header.portsOffset =
      header.interruptsOffset + header.interruptCount * uint32_t{sizeof(DeviceInterrupt)};
  header.stringsOffset = header.portsOffset + header.portCount * uint32_t{sizeof(DevicePort)};
  header.stringsSize = static_cast<uint32_t>(text.size());
  header.tableSize = header.stringsOffset + header.stringsSize;

  // Every section above starts on a multiple of eight, since each preceding section is a whole
  // number of eight-byte items and the header is 64 bytes. The reader checks this too.
  auto extent = alignUp<size_t>(header.tableSize, kPageSize);
  auto pages = extent / kPageSize;

  unsigned order = 0;
  while ((size_t{1} << order) < pages) {
    ++order;
  }

  if (order > kMaxAllocationOrder) {
    DbgPrintf("The device table needs %llu bytes, more than one allocation allows",
              static_cast<unsigned long long>(header.tableSize));
    return false;
  }

  physaddr_t physical = 0;
  try {
    physical = allocatePages(order, true, kNoAddressLimit);
    countKernelPages(KernelUse::kDevices, int64_t{1} << order);
  } catch (const std::exception &) {
    DbgPrintf("No memory for the device table");
    return false;
  }

  // Written through the direct map, which covers every allocator page. The pageset over them is
  // never released, so these pages leave the allocator permanently, as intended: user space reads
  // the table for the life of the machine.
  auto base = static_cast<uint8_t *>(physicalAddressToVirtual(physical));
  memcpy(base, &header, sizeof(header));
  memcpy(base + header.nodesOffset, nodes.data(), nodes.size() * sizeof(WireNode));
  memcpy(base + header.registersOffset, registers.data(),
         registers.size() * sizeof(DeviceRegister));
  memcpy(base + header.interruptsOffset, interrupts.data(),
         interrupts.size() * sizeof(DeviceInterrupt));
  memcpy(base + header.portsOffset, ports.data(), ports.size() * sizeof(DevicePort));
  memcpy(base + header.stringsOffset, text.data(), text.size());

  DeviceTablePageset = Pageset::createPhysical(physical, extent);

  DbgPrintf("The device table describes %u devices in %u bytes", header.nodeCount,
            header.tableSize);
  return true;
}
} // namespace desktop::kernel

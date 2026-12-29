/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GICv3 Interrupt Translation Service
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/boot.h>
#include <arch/gic.h>
#include <arch/interrupt_controller.h>
#include <arch/pte.h>
#include <cstring>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>
#include <kernel/spinlock.h>

// The ITS turns a device's write of an EventID into an LPI. The rest of the kernel sees neither:
// the 32 LPIs here are mapped to the logical message lines the generic Interrupt object owns, and
// PCI only supplies a requester ID and receives an address and data to write.

namespace desktop::kernel {
namespace {
constexpr size_t kControl = 0x0000;
constexpr size_t kType = 0x0008;
constexpr size_t kCommandQueueBase = 0x0080;
constexpr size_t kCommandWriter = 0x0088;
constexpr size_t kCommandReader = 0x0090;
constexpr size_t kTableBase = 0x0100;
constexpr size_t kTableStride = 8;
constexpr size_t kTranslator = 0x10040;

constexpr size_t kRedistributorControl = 0x0000;
constexpr size_t kRedistributorType = 0x0008;
constexpr size_t kRedistributorPropertyBase = 0x0070;
constexpr size_t kRedistributorPendingBase = 0x0078;
constexpr size_t kRedistributorStride = 0x20000;
constexpr uint64_t kRedistributorLast = 1 << 4;
constexpr uint32_t kRedistributorEnableLpis = 1 << 0;
constexpr uint32_t kRedistributorWritePending = 1 << 3;
constexpr uint32_t kItsEnable = 1 << 0;
constexpr uint32_t kItsQuiescent = 1u << 31;

constexpr uint64_t kValid = uint64_t{1} << 63;
constexpr uint64_t kInnerShareable = uint64_t{3} << 10;
constexpr uint64_t kWriteBackCache = uint64_t{7} << 59;
constexpr uint64_t kOuterWriteBackCache = uint64_t{7} << 53;
constexpr uint64_t kTablePage64K = uint64_t{2} << 8;
constexpr size_t kTablePageSize = 0x10000;
constexpr size_t kCommandSize = 32;
constexpr size_t kCommandQueueSize = kTablePageSize;
constexpr unsigned kIttEventBits = 5;
constexpr unsigned kIttSizeField = kIttEventBits - 1;

constexpr uint8_t kCommandMove = 0x01;
constexpr uint8_t kCommandSync = 0x05;
constexpr uint8_t kCommandMapDevice = 0x08;
constexpr uint8_t kCommandMapCollection = 0x09;
constexpr uint8_t kCommandMapInterrupt = 0x0a;
constexpr uint8_t kCommandDiscard = 0x0f;

volatile uint8_t *Registers;
physaddr_t RegistersPhysical;

uint64_t *CommandQueue;
uint64_t CommandWriter;
uint64_t IttEntrySize;

// One collection per redistributor, numbered in the order of their frames, so an LPI can be moved
// to any processor. Frames past as many as the kernel starts processors are not used.
constexpr unsigned kMaxCollections = boot::kMaxProcessors;
struct Collection {
  volatile uint8_t *redistributor = nullptr;

  // The redistributor's processor as GICR_TYPER packs its affinity, and what MAPC and SYNC name it
  // by.
  uint64_t affinity = 0;
  uint64_t target = 0;
};
Collection Collections[kMaxCollections];
unsigned CollectionCount;

// The boot processor's, which every LPI is mapped to until it is moved, and which SYNC waits on for
// commands that concern no processor.
unsigned BootCollection;
uint64_t CollectionTarget;

uint32_t RequesterBase;
uint32_t DeviceBase;
uint32_t RequesterCount;
uint32_t RequesterMask;
uint32_t MaximumDeviceId;

bool Initialized;
bool LineTaken[kMessageInterruptCount];

// At most one device per line can be live, so 32 records is a strict upper bound even when a device
// uses several lines. Each gets a page from a permanent contiguous block, so nothing is allocated
// under the ITS lock.
struct Device {
  bool used = false;
  uint32_t requester = 0;
  uint32_t deviceId = 0;
  unsigned references = 0;
  physaddr_t itt = 0;
};

Device Devices[kMessageInterruptCount];
Spinlock MessageLock{"interrupt messages"};

uint32_t read32(const volatile uint8_t *base, size_t offset) {
  return *reinterpret_cast<const volatile uint32_t *>(base + offset);
}

void write32(volatile uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
}

uint64_t read64(const volatile uint8_t *base, size_t offset) {
  return *reinterpret_cast<const volatile uint64_t *>(base + offset);
}

void write64(volatile uint8_t *base, size_t offset, uint64_t value) {
  *reinterpret_cast<volatile uint64_t *>(base + offset) = value;
}

unsigned orderFor(size_t bytes) {
  auto pages = (bytes + kPageSize - 1) / kPageSize;
  unsigned order = 0;
  while ((size_t{1} << order) < pages) {
    ++order;
  }
  return order;
}

// Never freed: the ITS reads these for the life of the machine.
physaddr_t allocateAligned(size_t bytes) {
  auto order = orderFor(bytes);
  auto physical = allocatePages(order, true);
  countKernelPages(KernelUse::kDevices, int64_t{1} << order);
  return physical;
}

bool waitFor32(const volatile uint8_t *base, size_t offset, uint32_t mask, uint32_t wanted) {
  for (unsigned attempt = 0; attempt < 10000000; ++attempt) {
    if ((read32(base, offset) & mask) == wanted) {
      return true;
    }
    cpuRelax();
  }
  return false;
}

bool submit(uint64_t word0, uint64_t word1, uint64_t word2, uint64_t word3 = 0) {
  auto command = CommandQueue + CommandWriter / sizeof(uint64_t);
  command[0] = word0;
  command[1] = word1;
  command[2] = word2;
  command[3] = word3;
  asm volatile("dsb ishst" ::: "memory");

  CommandWriter = (CommandWriter + kCommandSize) % kCommandQueueSize;
  write64(Registers, kCommandWriter, CommandWriter);

  // A stuck ITS is a failed interrupt controller; do not spin forever inside a system call.
  for (unsigned attempt = 0; attempt < 10000000; ++attempt) {
    if ((read64(Registers, kCommandReader) & (kCommandQueueSize - 1)) == CommandWriter) {
      return true;
    }
    cpuRelax();
  }
  return false;
}

bool sync() { return submit(kCommandSync, 0, CollectionTarget); }

bool mapDevice(const Device &device, bool valid) {
  auto word0 = uint64_t{kCommandMapDevice} | (uint64_t{device.deviceId} << 32);
  auto word1 = uint64_t{kIttSizeField};
  auto word2 = valid ? (kValid | (device.itt & 0x000fffffffffff00ULL)) : 0;
  return submit(word0, word1, word2) && sync();
}

bool mapInterrupt(const Device &device, unsigned event, unsigned lpi) {
  auto word0 = uint64_t{kCommandMapInterrupt} | (uint64_t{device.deviceId} << 32);
  auto word1 = uint64_t{event} | (uint64_t{lpi} << 32);
  return submit(word0, word1, BootCollection) && sync();
}

bool move(const Device &device, unsigned event, unsigned collection) {
  auto word0 = uint64_t{kCommandMove} | (uint64_t{device.deviceId} << 32);
  return submit(word0, event, collection) &&
         submit(kCommandSync, 0, Collections[collection].target);
}

// The affinity GICR_TYPER reports for a processor with this MPIDR_EL1 affinity.
uint64_t packAffinity(uint64_t affinity) {
  return (affinity & 0xffffff) | (((affinity >> 32) & 0xff) << 24);
}

bool discard(const Device &device, unsigned event) {
  auto word0 = uint64_t{kCommandDiscard} | (uint64_t{device.deviceId} << 32);
  return submit(word0, event, 0) && sync();
}

bool translateRequester(uint32_t requester, uint32_t &deviceId) {
  auto masked = requester & RequesterMask;
  if ((masked < RequesterBase) || ((masked - RequesterBase) >= RequesterCount)) {
    return false;
  }

  auto translated = uint64_t{DeviceBase} + masked - RequesterBase;
  if (translated > MaximumDeviceId) {
    return false;
  }

  deviceId = static_cast<uint32_t>(translated);
  return true;
}

Device *findDevice(uint32_t requester) {
  for (auto &device : Devices) {
    if (device.used && (device.requester == requester)) {
      return &device;
    }
  }
  return nullptr;
}

Device *newDevice(uint32_t requester, uint32_t deviceId) {
  for (auto &device : Devices) {
    if (!device.used) {
      device.used = true;
      device.requester = requester;
      device.deviceId = deviceId;
      device.references = 0;
      memset(physicalAddressToVirtual(device.itt), 0, kPageSize);
      asm volatile("dsb ishst" ::: "memory");
      return &device;
    }
  }
  return nullptr;
}

bool configureTable(unsigned index, uint64_t original, size_t entries) {
  auto entrySize = ((original >> 48) & 0x1f) + 1;
  auto bytes = entries * entrySize;
  auto allocation = (size_t{1} << orderFor(std::max(bytes, kTablePageSize))) * kPageSize;
  auto physical = allocateAligned(allocation);
  auto pages = allocation / kTablePageSize;

  auto readonly = original & ((uint64_t{7} << 56) | (uint64_t{0x1f} << 48));
  auto programmed = kValid | kWriteBackCache | kOuterWriteBackCache | kInnerShareable |
                    kTablePage64K | readonly | (physical & 0x0000ffffffff0000ULL) | (pages - 1);
  write64(Registers, kTableBase + index * kTableStride, programmed);
  return read64(Registers, kTableBase + index * kTableStride) & kValid;
}

// Declared here because initialization tests the whole path before reporting success. The board
// reaches these through the struct rather than by name (see interrupt_controller.h).
bool allocate(uint32_t requester, unsigned &line);
void release(uint32_t requester, unsigned line);
bool target(uint32_t requester, unsigned line, uint64_t affinity, uint64_t &address,
            uint32_t &data);

physaddr_t doorbell();

constexpr MessageInterruptController Controller = {allocate, release, target, doorbell};
} // namespace

bool initializeIts(const boot::MemoryRange &registers, const boot::MemoryRange &redistributors,
                   uint32_t requesterBase, uint32_t deviceBase, uint32_t requesterCount,
                   uint32_t requesterMask) {
  RegistersPhysical = registers.start;
  Registers = mapDeviceRegisters(registers.start, registers.size);
  RequesterBase = requesterBase;
  DeviceBase = deviceBase;
  RequesterCount = requesterCount;
  RequesterMask = requesterMask;

  write32(Registers, kControl, 0);
  if (!waitFor32(Registers, kControl, kItsQuiescent, kItsQuiescent)) {
    return false;
  }

  auto type = read64(Registers, kType);
  IttEntrySize = ((type >> 4) & 0xf) + 1;
  auto deviceBits = static_cast<unsigned>(((type >> 13) & 0x1f) + 1);
  MaximumDeviceId = (deviceBits >= 32) ? 0xffffffffu : ((uint32_t{1} << deviceBits) - 1);

  // Every redistributor, each a collection's target, found before the other processors start.
  // GITS_TYPER.PTA decides whether a target is the redistributor's physical address or its
  // processor number.
  auto packed = packAffinity(readAffinity());
  auto foundBoot = false;
  auto frames = mapDeviceRegisters(redistributors.start, redistributors.size);
  for (size_t offset = 0; (offset + kRedistributorStride <= redistributors.size) &&
                          (CollectionCount < kMaxCollections);
       offset += kRedistributorStride) {
    auto frame = frames + offset;
    auto redistributorType = read64(frame, kRedistributorType);
    auto &collection = Collections[CollectionCount];
    collection.redistributor = frame;
    collection.affinity = redistributorType >> 32;
    collection.target = (type & (uint64_t{1} << 19))
                            ? ((redistributors.start + offset) & 0x0000ffffffff0000ULL)
                            : (((redistributorType >> 8) & 0xffff) << 16);
    if (collection.affinity == packed) {
      BootCollection = CollectionCount;
      foundBoot = true;
    }
    ++CollectionCount;
    if (redistributorType & kRedistributorLast) {
      break;
    }
  }
  if (!foundBoot) {
    return false;
  }
  CollectionTarget = Collections[BootCollection].target;

  // Program the device and collection BASERs. Other table types are optional caches and stay
  // invalid. The device table covers the DeviceID range the firmware map uses.
  bool deviceTable = false;
  bool collectionTable = false;
  auto requestedLast = uint64_t{deviceBase} + requesterCount - 1;
  auto deviceEntries = static_cast<size_t>(std::min<uint64_t>(requestedLast, MaximumDeviceId) + 1);
  for (unsigned index = 0; index < 8; ++index) {
    auto table = read64(Registers, kTableBase + index * kTableStride);
    auto tableType = static_cast<unsigned>((table >> 56) & 7);
    if ((tableType == 1) && !deviceTable) {
      deviceTable = configureTable(index, table, deviceEntries);
    } else if ((tableType == 4) && !collectionTable) {
      collectionTable = configureTable(index, table, CollectionCount);
    }
  }
  if (!deviceTable || !collectionTable) {
    return false;
  }

  auto queuePhysical = allocateAligned(kCommandQueueSize);
  CommandQueue = static_cast<uint64_t *>(physicalAddressToVirtual(queuePhysical));
  CommandWriter = 0;
  auto queueBase = kValid | kWriteBackCache | kOuterWriteBackCache | kInnerShareable |
                   (queuePhysical & 0x0000fffffffff000ULL);
  write64(Registers, kCommandQueueBase, queueBase);
  write64(Registers, kCommandWriter, 0);

  // IDbits=13 means 14-bit INTIDs, enough for LPIs 8192 through 8223. Every redistributor shares
  // the property table and has a pending table of its own. Both are 64 KB aligned because PENDBASER
  // requires it; the property table only needs a byte per LPI but is overallocated to share the
  // same lifetime.
  auto propertyPhysical = allocateAligned(kTablePageSize);
  auto property = static_cast<uint8_t *>(physicalAddressToVirtual(propertyPhysical));
  for (unsigned i = 0; i < kMessageInterruptCount; ++i) {
    property[i] = static_cast<uint8_t>((priorityForIrql(Irql::kDevice) & 0xfc) | 1);
  }
  asm volatile("dsb ishst" ::: "memory");

  auto propertyBase = (propertyPhysical & 0x0000fffffffff000ULL) | (uint64_t{7} << 7) |
                      kInnerShareable | (uint64_t{7} << 56) | uint64_t{13};
  for (unsigned index = 0; index < CollectionCount; ++index) {
    auto redistributor = Collections[index].redistributor;
    auto pendingPhysical = allocateAligned(kTablePageSize);
    auto pendingBase = (pendingPhysical & 0x0000ffffffff0000ULL) | (uint64_t{7} << 7) |
                       kInnerShareable | (uint64_t{7} << 56) | (uint64_t{1} << 62);
    auto redistributorControl = read32(redistributor, kRedistributorControl);
    if (redistributorControl & kRedistributorEnableLpis) {
      write32(redistributor, kRedistributorControl,
              redistributorControl & ~kRedistributorEnableLpis);
      if (!waitFor32(redistributor, kRedistributorControl, kRedistributorWritePending, 0)) {
        return false;
      }
    }

    write64(redistributor, kRedistributorPropertyBase, propertyBase);
    write64(redistributor, kRedistributorPendingBase, pendingBase);
    write32(redistributor, kRedistributorControl,
            read32(redistributor, kRedistributorControl) | kRedistributorEnableLpis);
  }

  // Reserve an ITT page for every possible requester before any interrupt is exposed.
  auto ittBlock = allocateAligned(kMessageInterruptCount * kPageSize);
  for (unsigned i = 0; i < kMessageInterruptCount; ++i) {
    Devices[i].itt = ittBlock + i * kPageSize;
  }

  asm volatile("dsb sy" ::: "memory");
  write32(Registers, kControl, kItsEnable);
  for (unsigned index = 0; index < CollectionCount; ++index) {
    if (!submit(kCommandMapCollection, 0, kValid | Collections[index].target | index) ||
        !submit(kCommandSync, 0, Collections[index].target)) {
      write32(Registers, kControl, 0);
      return false;
    }
  }

  Initialized = true;
#ifdef DBG
  // Exercise every command used after boot before a driver depends on it. The requester comes from
  // the firmware map, so this works on boards whose requester range does not start at zero. A
  // processor cannot generate the device write that delivers the LPI; xHCI's first interrupt covers
  // that.
  unsigned testLine;
  uint64_t testAddress = 0;
  uint32_t testData = 0;
  if (!allocate(requesterBase, testLine) ||
      !target(requesterBase, testLine, readAffinity(), testAddress, testData)) {
    Initialized = false;
    write32(Registers, kControl, 0);
    return false;
  }
  release(requesterBase, testLine);
#endif
  installMessageInterruptController(Controller);
  DbgPrintf("GICv3 ITS at %lx, requester IDs %x-%x, %lu-byte ITT entries", RegistersPhysical,
            requesterBase, requesterBase + requesterCount - 1, IttEntrySize);
  return true;
}

namespace {
bool allocate(uint32_t requester, unsigned &line) {
  if (!Initialized) {
    return false;
  }

  Spinlock::Region lock(MessageLock);

  unsigned slot = kMessageInterruptCount;
  for (unsigned i = 0; i < kMessageInterruptCount; ++i) {
    if (!LineTaken[i]) {
      slot = i;
      break;
    }
  }
  if (slot == kMessageInterruptCount) {
    return false;
  }

  uint32_t deviceId;
  if (!translateRequester(requester, deviceId)) {
    return false;
  }

  auto device = findDevice(requester);
  auto created = false;
  if (!device) {
    device = newDevice(requester, deviceId);
    if (!device || !mapDevice(*device, true)) {
      if (device) {
        device->used = false;
      }
      return false;
    }
    created = true;
  }

  if (!mapInterrupt(*device, slot, kLpiBase + slot)) {
    if (created) {
      mapDevice(*device, false);
      device->used = false;
    }
    return false;
  }

  ++device->references;
  LineTaken[slot] = true;
  line = wiredInterruptLineCount() + slot;
  return true;
}

void release(uint32_t requester, unsigned line) {
  if (!Initialized || (line < wiredInterruptLineCount()) || (line >= interruptLineCount())) {
    return;
  }

  Spinlock::Region lock(MessageLock);
  auto slot = line - wiredInterruptLineCount();
  if (!LineTaken[slot]) {
    return;
  }

  auto device = findDevice(requester);
  if (!device) {
    return;
  }

  discard(*device, slot);
  LineTaken[slot] = false;
  if (device->references) {
    --device->references;
  }
  if (!device->references) {
    mapDevice(*device, false);
    device->used = false;
  }
}

bool target(uint32_t requester, unsigned line, uint64_t affinity, uint64_t &address,
            uint32_t &data) {
  if (!Initialized || (line < wiredInterruptLineCount()) || (line >= interruptLineCount())) {
    return false;
  }

  Spinlock::Region lock(MessageLock);
  auto slot = line - wiredInterruptLineCount();
  auto device = findDevice(requester);
  if (!LineTaken[slot] || !device) {
    return false;
  }

  auto packed = packAffinity(affinity);
  auto collection = CollectionCount;
  for (unsigned index = 0; index < CollectionCount; ++index) {
    if (Collections[index].affinity == packed) {
      collection = index;
    }
  }
  if ((collection == CollectionCount) || !move(*device, slot, collection)) {
    return false;
  }

  address = RegistersPhysical + kTranslator;
  data = slot;
  return true;
}

physaddr_t doorbell() { return RegistersPhysical + (kTranslator & ~(kPageSize - 1)); }
} // namespace
} // namespace desktop::kernel

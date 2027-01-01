/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: PCIe
 *   Desktop Tools
 **********************************************************/
#include "pcie.h"

#include "input.h"
#include "monitor.h"
#include "power.h"
#include "smc.h"

namespace desktop::macmodel {
namespace {
// One processor at a time, whichever of these it is using. Taken before the pins', the SMC's and
// the interrupt controller's.
Lock PcieLock;

constexpr uint64_t kConfiguration = 0x590000000;
constexpr uint64_t kConfigurationSize = 0x1000000;
constexpr uint64_t kShared = 0x580000000;
constexpr uint64_t kSharedSize = 0x100000;
constexpr unsigned kPortCount = 2;
constexpr uint64_t kPorts = 0x581000000;
constexpr uint64_t kPortStride = 0x1000000;
constexpr uint64_t kPortSize = 0x4000;
constexpr uint64_t kUnits = kPorts + 0x8000;

// The windows devices are in, and the addresses they have on the bus.
struct Window {
  uint64_t address;
  uint64_t busAddress;
  uint64_t size;
};
constexpr Window kWindows[] = {{0x5a0000000, 0x5a0000000, 0x20000000},
                               {0x5c0000000, 0xc0000000, 0x40000000}};

constexpr uint64_t kMilliseconds = 1000000;

uint64_t MemoryBase;
uint64_t MemorySize;

bool within(uint64_t address, uint64_t base, uint64_t size) {
  return (address >= base) && (address - base < size);
}

/**********************************************************
 *   Configuration space
 **********************************************************/

constexpr uint32_t kCommandWord = 1;
constexpr uint32_t kDecodesMemory = 1u << 1;
constexpr uint32_t kMayTransfer = 1u << 2;

// A function's first registers, and the bits of each that can be written.
constexpr uint32_t kHeaderWords = 48;
struct Header {
  uint32_t words[kHeaderWords];
  uint32_t writable[kHeaderWords];

  uint32_t read(uint32_t offset) const {
    return (offset / 4 < kHeaderWords) ? words[offset / 4] : 0;
  }
  void write(uint32_t offset, uint32_t value) {
    if (auto word = offset / 4; word < kHeaderWords) {
      words[word] = (words[word] & ~writable[word]) | (value & writable[word]);
    }
  }
};

constexpr uint32_t kCapabilities = 1u << 20;
constexpr uint32_t kExpress = 0x70;

// A port as the system sees it, with its windows open at address zero, as resetting one leaves it.
constexpr Header bridge() {
  Header header = {};
  header.words[0] = 0x100c106b;
  header.words[1] = kCapabilities;
  header.writable[1] = 0x547;
  header.words[2] = 0x06040001;
  header.words[3] = 0x00010000;
  header.writable[0x18 / 4] = 0x00ffffff;
  header.writable[0x20 / 4] = 0xfff0fff0;
  header.words[0x24 / 4] = 0x00010001;
  header.writable[0x24 / 4] = 0xfff0fff0;
  header.writable[0x28 / 4] = ~0u;
  header.writable[0x2c / 4] = ~0u;
  header.words[0x34 / 4] = kExpress;
  header.writable[0x3c / 4] = 0xffff00ff;
  header.words[kExpress / 4] = 0x00420010;
  header.writable[(kExpress + 8) / 4] = 0xffff;
  header.writable[(kExpress + 16) / 4] = 0xffff;
  return header;
}

// The device, which has the identifiers of QEMU's iommu-testdev and windows laid out as the
// wireless card's are: one for its registers, and a larger one, which has nothing in it.
constexpr uint32_t kMessageCapability = 0x50;
constexpr uint32_t kRegisterWindow = 0x10;
constexpr uint32_t kLargeWindow = 0x18;
constexpr uint64_t kRegisterWindowSize = 0x1000;
constexpr uint64_t kLargeWindowSize = 0x1000000;
constexpr Header endpoint() {
  Header header = {};
  header.words[0] = 0x00051b36;
  header.words[1] = kCapabilities;
  header.writable[1] = 0x547;
  header.words[2] = 0xff000000;
  header.words[kRegisterWindow / 4] = 0x4;
  header.writable[kRegisterWindow / 4] = ~uint32_t{kRegisterWindowSize - 1};
  header.writable[kRegisterWindow / 4 + 1] = ~0u;
  header.words[kLargeWindow / 4] = 0x4;
  header.writable[kLargeWindow / 4] = ~uint32_t{kLargeWindowSize - 1};
  header.writable[kLargeWindow / 4 + 1] = ~0u;
  header.words[0x34 / 4] = kMessageCapability;
  header.writable[0x3c / 4] = 0xff;
  header.words[kMessageCapability / 4] = 0x00800005 | (kExpress << 8);
  header.writable[kMessageCapability / 4] = 0x00710000;
  header.writable[kMessageCapability / 4 + 1] = ~3u;
  header.writable[kMessageCapability / 4 + 2] = ~0u;
  header.writable[kMessageCapability / 4 + 3] = 0xffff;
  header.words[kExpress / 4] = 0x00020010;
  header.words[(kExpress + 4) / 4] = 1u << 28;
  header.writable[(kExpress + 8) / 4] = 0xffff;
  header.writable[(kExpress + 16) / 4] = 0xffff;
  return header;
}

uint64_t pair(const Header &header, uint32_t offset, uint32_t mask) {
  return (uint64_t{header.read(offset + 4)} << 32) | (header.read(offset) & mask);
}

/**********************************************************
 *   The IOMMUs
 **********************************************************/

constexpr uint32_t kStreams = 16;
constexpr uint32_t kTablesPerStream = 4;
constexpr uint32_t kPageBits = 14;
constexpr uint32_t kIndexBits = 11;
constexpr uint32_t kCacheSize = 64;
constexpr uint32_t kUnitLine[kPortCount] = {0x4f7, 0x4fa};

// What an error says: that there is one, and of what kind.
constexpr uint32_t kErrorPending = 1u << 31;
constexpr uint32_t kNoTable = 1u << 0;
constexpr uint32_t kNoRegion = 1u << 1;
constexpr uint32_t kNoPage = 1u << 2;
constexpr uint32_t kErrorWriting = 1u << 3;

struct Unit {
  uint32_t streams;
  uint32_t enabled;
  uint32_t control[kStreams];
  uint32_t tables[kStreams * kTablesPerStream];
  uint32_t error;
  uint64_t errorAddress;

  // Translations it has made, which it goes on using until it is told to forget them.
  struct Cached {
    uint64_t page;
    uint64_t entry;
    uint32_t stream;
    bool valid;
  } cache[kCacheSize];
};

uint64_t tableEntry(uint64_t table, uint64_t index) {
  auto address = table + index * 8;
  if (!within(address, MemoryBase, MemorySize)) {
    fail("an IOMMU's table outside memory, at", address);
  }
  return *reinterpret_cast<volatile uint64_t *>(address);
}

// Where a device's address is in memory. False if it is nowhere, having raised the error.
bool translate(Unit &unit, unsigned number, uint32_t stream, uint64_t address, uint64_t &physical) {
  constexpr uint32_t kTranslates = 1u << 7;
  constexpr uint32_t kTableValid = 1u << 31;
  constexpr uint64_t kIndex = (1u << kIndexBits) - 1;
  constexpr uint64_t kValid = 1;
  constexpr uint64_t kWholePage = uint64_t{0xfff} << 40;
  auto target = [](uint64_t entry) { return (entry & 0xfffffffc00) << 4; };

  uint64_t entry = 0;
  uint32_t error = 0;
  auto page = address >> kPageBits;
  auto &cached = unit.cache[(page + stream) % kCacheSize];
  if (cached.valid && (cached.page == page) && (cached.stream == stream)) {
    entry = cached.entry;
  } else if (auto root = unit.tables[stream * kTablesPerStream];
             !(unit.enabled & (1u << stream)) || !(unit.control[stream] & kTranslates) ||
             !(root & kTableValid)) {
    error = kNoTable;
  } else if (address >> 32) {
    error = kNoRegion;
  } else {
    auto region = tableEntry(uint64_t{root & ~kTableValid} << 12, (page >> kIndexBits) & kIndex);
    entry = (region & kValid) ? tableEntry(target(region), page & kIndex) : 0;
    error = !(region & kValid) ? kNoRegion : !(entry & kValid) ? kNoPage : 0;
  }

  if (error) {
    if (!(unit.error & kErrorPending)) {
      unit.error = kErrorPending | (stream << 24) | kErrorWriting | error;
      unit.errorAddress = address;
    }
    setLine(kUnitLine[number], true);
    return false;
  }
  if ((entry >> 40) != (kWholePage >> 40)) {
    fail("an IOMMU's entry for less than a page,", entry);
  }
  cached = {page, entry, stream, true};
  physical = target(entry) | (address & ((1u << kPageBits) - 1));
  return true;
}

uint32_t readUnit(const Unit &unit, uint64_t offset) {
  switch (offset) {
  case 0x20:
  case 0x60:
    return 0;
  case 0x34:
    return unit.streams;
  case 0x40:
    return unit.error;
  case 0x50:
    return static_cast<uint32_t>(unit.errorAddress);
  case 0x54:
    return static_cast<uint32_t>(unit.errorAddress >> 32);
  case 0xfc:
    return unit.enabled;
  default:
    fail("a read of an IOMMU register that is not modeled,", offset);
  }
}

void writeUnit(Unit &unit, unsigned number, uint64_t offset, uint32_t value) {
  constexpr uint32_t kForget = 1u << 20;
  if ((offset == 0x20) && (value == kForget)) {
    for (auto &cached : unit.cache) {
      cached.valid = cached.valid && !(unit.streams & (1u << cached.stream));
    }
  } else if (offset == 0x34) {
    unit.streams = value;
  } else if (offset == 0x40) {
    unit.error &= ~value;
    if (!(unit.error & kErrorPending)) {
      setLine(kUnitLine[number], false);
    }
  } else if (offset == 0xfc) {
    unit.enabled = value;
  } else if (within(offset, 0x100, sizeof(unit.control))) {
    unit.control[(offset - 0x100) / 4] = value;
  } else if (within(offset, 0x200, sizeof(unit.tables))) {
    unit.tables[(offset - 0x200) / 4] = value;
  } else {
    fail("a write to an IOMMU register that is not modeled,", offset);
  }
}

/**********************************************************
 *   The ports
 **********************************************************/

constexpr uint32_t kIdentities = 64;
constexpr uint32_t kIdentityValid = 1u << 31;

struct Port {
  Header header = bridge();
  Unit unit = {};

  // Its lane's registers, in the window the ports share.
  uint32_t laneClocks = 0;
  uint32_t laneControl = 0;
  uint64_t clockedAt = 0;

  uint32_t training = 0;
  uint32_t messages = 0;
  uint32_t messageBase = 0;
  uint32_t messageAddress = 0;
  uint32_t clock = 0;
  uint32_t referenceClock = 0;
  uint32_t reset = 0;
  uint32_t identities[kIdentities] = {};
  uint64_t linkedAt = 0;
};
constinit Port Ports[kPortCount];

// The pin each port's device is held in reset with, and the one its clock is asked for on.
constexpr uint32_t kFirstResetPin = 4;
constexpr uint32_t kFirstClockPin = 0;

constexpr uint32_t kClocksWanted = (1u << 0) | (1u << 1);
constexpr uint32_t kClocksOut = (1u << 9) | (1u << 10);

// The clocks the lane was asked for are given one bit pair up, while it is being configured.
uint32_t givenClocks(const Port &port) { return (port.laneClocks & kClocksWanted) << 2; }

uint32_t readLane(const Port &port, uint64_t offset) {
  switch (offset) {
  case 0x00:
    return port.laneClocks;
  case 0x04:
    return port.laneControl;
  default:
    fail("a read of a PCIe register that is not modeled, of a lane,", offset);
  }
}

void writeLane(Port &port, unsigned number, uint64_t offset, uint32_t value) {
  constexpr uint32_t kConfiguring = 1u << 15;
  if (offset == 0x04) {
    port.laneControl = value;
    return;
  }
  if (offset) {
    fail("a write to a PCIe register that is not modeled, of a lane,", offset);
  }
  if ((value & kClocksWanted) && (functionOf(kFirstClockPin + number) != 1)) {
    fail("a PCIe device's clock asked for without the pin of its port", number);
  }
  auto given = givenClocks(port);
  port.laneClocks = (value & (kClocksWanted | kClocksOut)) | given;
  if (port.laneControl & kConfiguring) {
    port.laneClocks |= givenClocks(port);
  }
}

bool ready(const Port &port) {
  return (port.clock & 1) && (port.referenceClock & 1) && (port.reset & 1) && port.clockedAt;
}

// The first port's device is there once it has power and a clock and is out of reset, each for as
// long as PCI Express says.
void train(Port &port, unsigned number) {
  auto powered = number ? 0 : wirelessPoweredSince();
  auto released = drivesHighSince(kFirstResetPin + number);
  if (!ready(port)) {
    fail("a PCIe link trained before its port was ready,", number);
  }
  if (!powered || !released || port.linkedAt) {
    return;
  }
  if (released < powered + 100 * kMilliseconds) {
    fail("a PCIe device let out of reset too soon after it had power, in ns", released - powered);
  }
  if (released < port.clockedAt + kMilliseconds / 10) {
    fail("a PCIe device let out of reset too soon after it had a clock, in ns",
         released - port.clockedAt);
  }
  port.linkedAt = nanoseconds();
}

uint32_t readPort(const Port &port, uint64_t offset) {
  switch (offset) {
  case 0x080:
    return port.training;
  case 0x124:
    return port.messages;
  case 0x208:
    return port.linkedAt ? 1 : 0;
  case 0x800:
    return port.clock;
  case 0x804:
    return ready(port) ? 1 : 0;
  case 0x810:
    return port.referenceClock;
  case 0x814:
    return port.reset;
  default:
    fail("a read of a PCIe port's register that is not modeled,", offset);
  }
}

void writePort(Port &port, unsigned number, uint64_t offset, uint32_t value) {
  switch (offset) {
  case 0x080:
    port.training = value;
    if (value & 1) {
      train(port, number);
    }
    return;
  case 0x124:
    port.messages = value;
    return;
  case 0x128:
    port.messageBase = value;
    return;
  case 0x168:
    port.messageAddress = value;
    return;
  case 0x800:
    port.clock = value;
    return;
  case 0x810:
    port.referenceClock = value;
    if ((value & 1) && ((port.laneClocks & kClocksOut) == kClocksOut) && givenClocks(port) &&
        !port.clockedAt) {
      port.clockedAt = nanoseconds();
    }
    return;
  case 0x814:
    port.reset = value;
    return;
  default:
    break;
  }
  if (!within(offset, 0x828, sizeof(port.identities))) {
    fail("a write to a PCIe port's register that is not modeled,", offset);
  }
  port.identities[(offset - 0x828) / 4] = value;
}

/**********************************************************
 *   The device
 *
 *   It has the registers of QEMU's iommu-testdev, which drivers/iommutest drives, and sends a
 *   message interrupt when a transfer is over, which QEMU's does not.
 **********************************************************/

constexpr uint32_t kIdle = 0xffffffff;
constexpr uint32_t kBusy = 0xfffffffe;
constexpr uint32_t kRefused = 0xdead0002;
constexpr uint32_t kPattern = 0x12345678;
constexpr uint32_t kFirstMessageLine = 0x62d;
constexpr uint32_t kMessageLines = 32;

struct Device {
  Header header = endpoint();
  uint32_t address[2] = {};
  uint32_t length = 0;
  uint32_t result = kIdle;
  uint64_t resetAt = 0;
  bool held = false;
};
constinit Device Tester;

uint16_t requester() { return static_cast<uint16_t>(Ports[0].header.read(0x18) & 0xff00); }

void checkMayTransfer() {
  if (!(Ports[0].header.words[kCommandWord] & kMayTransfer)) {
    fail("a transfer through a PCIe port that passes none on, from", requester());
  }
  if (!(Tester.header.words[kCommandWord] & kMayTransfer)) {
    fail("a transfer by a PCI device that may make none,", requester());
  }
}

void sendMessage() {
  const auto &header = Tester.header;
  const auto &port = Ports[0];
  constexpr uint32_t kEnabled = 1u << 16;
  if (!(header.read(kMessageCapability) & kEnabled)) {
    return;
  }
  auto address = pair(header, kMessageCapability + 4, ~0u);
  auto line = port.messageBase + header.read(kMessageCapability + 12);
  if (!(port.messages & 1) || (address != port.messageAddress)) {
    fail("a message interrupt its port does not take, to", address);
  }
  if (line >= kMessageLines) {
    fail("a message interrupt there is no line for,", line);
  }
  raiseEdge(kFirstMessageLine + line);
}

void transfer() {
  checkMayTransfer();
  uint32_t stream = kStreams;
  for (auto identity : Ports[0].identities) {
    if ((identity & kIdentityValid) && ((identity & 0xffff) == requester())) {
      stream = (identity >> 16) & 0xf;
    }
  }
  if (stream == kStreams) {
    fail("a transfer by a device its port has no stream for,", requester());
  }

  uint64_t physical = 0;
  auto address = (uint64_t{Tester.address[1]} << 32) | Tester.address[0];
  if ((Tester.length != sizeof(kPattern)) || (address % sizeof(kPattern))) {
    fail("a transfer that is not of one word, to", address);
  }
  if (translate(Ports[0].unit, 0, stream, address, physical)) {
    if (!within(physical, MemoryBase, MemorySize)) {
      fail("a transfer outside memory, to", physical);
    }
    *reinterpret_cast<volatile uint32_t *>(physical) = kPattern;
    Tester.result = 0;
  } else {
    Tester.result = kRefused;
  }
  asm volatile("dsb sy" ::: "memory");
  sendMessage();
}

uint32_t readDevice(uint64_t offset) {
  switch (offset) {
  case 0x00:
    if (Tester.result == kBusy) {
      transfer();
    }
    return 0;
  case 0x10:
    return Tester.result;
  default:
    fail("a read of a register the PCI device does not have,", offset);
  }
}

void writeDevice(uint64_t offset, uint32_t value) {
  switch (offset) {
  case 0x04:
  case 0x08:
    Tester.address[offset / 4 - 1] = value;
    return;
  case 0x0c:
    Tester.length = value;
    return;
  case 0x14:
    Tester.result = (value & 1) ? kBusy : kIdle;
    return;
  case 0x1c:
  case 0x20:
    return;
  default:
    fail("a write to a register the PCI device does not have,", offset);
  }
}

// Which of the device's windows an address is in, by where the window's register is in its header,
// and how far into it. The port has to send the address on, and the device to answer.
uint32_t windowAt(uint64_t address, uint64_t &offset) {
  uint64_t bus = 0;
  for (const auto &window : kWindows) {
    if (within(address, window.address, window.size)) {
      bus = window.busAddress + (address - window.address);
    }
  }

  const auto &port = Ports[0].header;
  auto memory = port.read(0x20);
  auto preferred = port.read(0x24);
  auto start = (uint64_t{port.read(0x28)} << 32) | ((preferred & 0xfff0) << 16);
  auto end = (uint64_t{port.read(0x2c)} << 32) | (preferred & 0xfff00000) | 0xfffff;
  auto passes =
      ((bus >= ((memory & 0xfff0) << 16)) && (bus <= ((memory & 0xfff00000) | 0xfffff))) ||
      ((bus >= start) && (bus <= end));
  if (!Ports[0].linkedAt || !passes || !(port.words[kCommandWord] & kDecodesMemory)) {
    fail("an access to a PCI device its port does not pass on, at", address);
  }

  if (Tester.held) {
    fail("a PCI device's registers reached while it is still in reset, at", address);
  }
  if (Tester.header.words[kCommandWord] & kDecodesMemory) {
    constexpr struct {
      uint32_t at;
      uint64_t size;
    } kOwn[] = {{kRegisterWindow, kRegisterWindowSize}, {kLargeWindow, kLargeWindowSize}};
    for (const auto &own : kOwn) {
      auto base = pair(Tester.header, own.at, ~0xfu);
      if (within(bus, base, own.size)) {
        offset = bus - base;
        return own.at;
      }
    }
  }
  fail("an access to a PCI device that does not answer, at", address);
}

// A function level reset, which device control asks for: the device is as it was when it got its
// power. As a Mac's wireless card does, it then stays in reset until device control is written
// again.
void writeEndpoint(uint32_t offset, uint32_t value) {
  constexpr uint32_t kReset = 1u << 15;
  if ((offset == kExpress + 8) && (value & kReset)) {
    if (Tester.header.words[kCommandWord] & kMayTransfer) {
      fail("a PCI device reset while it may make requests,", requester());
    }
    Tester = {};
    Tester.resetAt = nanoseconds();
    Tester.held = true;
    return;
  }
  if (offset == kExpress + 8) {
    Tester.held = false;
  }
  Tester.header.write(offset, value);
}

// The function an address in configuration space is for, or null if it has none. What is behind a
// port is asked nothing before the link has been up for a tenth of a second, nor for as long after
// it was reset.
Header *functionAt(uint64_t offset) {
  auto bus = static_cast<uint32_t>(offset >> 20);
  auto device = static_cast<uint32_t>(offset >> 15) & 0x1f;
  auto function = static_cast<uint32_t>(offset >> 12) & 7;
  if (!bus) {
    return ((device < kPortCount) && !function) ? &Ports[device].header : nullptr;
  }
  for (auto &port : Ports) {
    auto buses = port.header.read(0x18);
    if ((bus < ((buses >> 8) & 0xff)) || (bus > ((buses >> 16) & 0xff)) || !port.linkedAt) {
      continue;
    }
    if (nanoseconds() - port.linkedAt < 100 * kMilliseconds) {
      fail("a PCI device asked something too soon after its link was up, on bus", bus);
    }
    if (Tester.resetAt && (nanoseconds() - Tester.resetAt < 100 * kMilliseconds)) {
      fail("a PCI device asked something too soon after its reset, on bus", bus);
    }
    return ((bus == ((buses >> 8) & 0xff)) && !device && !function) ? &Tester.header : nullptr;
  }
  fail("configuration space read where no PCIe link is up, on bus", bus);
}
} // namespace

void setPcieMemory(uint64_t base, uint64_t size) {
  MemoryBase = base;
  MemorySize = size;
}

bool isPcieConfiguration(uint64_t address) {
  return within(address, kConfiguration, kConfigurationSize);
}

bool isPcieWindow(uint64_t address) {
  for (const auto &window : kWindows) {
    if (within(address, window.address, window.size)) {
      return true;
    }
  }
  return false;
}

bool isPcie(uint64_t address) {
  return isPcieConfiguration(address) || isPcieWindow(address) ||
         within(address, kShared, kSharedSize) || within(address, kPorts, kPortCount * kPortStride);
}

uint32_t readPcie(uint64_t address, unsigned size) {
  constexpr uint64_t kLanes = kShared + 0x84000;
  constexpr uint64_t kLaneStride = 0x4000;
  Region region(PcieLock);
  needPower(kPcieSystem, address);
  if (isPcieConfiguration(address)) {
    auto offset = static_cast<uint32_t>(address & 0xfff);
    auto *header = functionAt(address - kConfiguration);
    auto word = header ? header->read(offset & ~3u) : ~0u;
    word >>= (offset & 3) * 8;
    return (size < 4) ? word & ((1u << (size * 8)) - 1) : word;
  }
  if (isPcieWindow(address)) {
    uint64_t offset = 0;
    return (windowAt(address, offset) == kRegisterWindow) ? readDevice(offset) : 0;
  }
  if (within(address, kLanes, kPortCount * kLaneStride)) {
    return readLane(Ports[(address - kLanes) / kLaneStride], (address - kLanes) % kLaneStride);
  }
  if (address < kPorts) {
    fail("a read of a PCIe register that is not modeled, at", address);
  }
  auto number = static_cast<unsigned>((address - kPorts) / kPortStride);
  auto offset = (address - kPorts) % kPortStride;
  if (within(offset, kUnits - kPorts, kPortSize)) {
    return readUnit(Ports[number].unit, offset - (kUnits - kPorts));
  }
  return readPort(Ports[number], offset);
}

void writePcie(uint64_t address, unsigned size, uint32_t value) {
  constexpr uint64_t kLanes = kShared + 0x84000;
  constexpr uint64_t kLaneStride = 0x4000;
  Region region(PcieLock);
  needPower(kPcieSystem, address);
  if (isPcieConfiguration(address)) {
    auto offset = static_cast<uint32_t>(address & 0xfff);
    auto *header = functionAt(address - kConfiguration);
    if (header) {
      auto shift = (offset & 3) * 8;
      auto mask = ((size < 4) ? (1u << (size * 8)) - 1 : ~0u) << shift;
      auto whole = (header->read(offset & ~3u) & ~mask) | ((value << shift) & mask);
      if (header == &Tester.header) {
        writeEndpoint(offset & ~3u, whole);
      } else {
        header->write(offset & ~3u, whole);
      }
    }
    return;
  }
  if (isPcieWindow(address)) {
    uint64_t offset = 0;
    if (windowAt(address, offset) == kRegisterWindow) {
      writeDevice(offset, value);
    }
    return;
  }
  if (within(address, kLanes, kPortCount * kLaneStride)) {
    auto number = static_cast<unsigned>((address - kLanes) / kLaneStride);
    writeLane(Ports[number], number, (address - kLanes) % kLaneStride, value);
    return;
  }
  if (address < kPorts) {
    fail("a write to a PCIe register that is not modeled, at", address);
  }
  auto number = static_cast<unsigned>((address - kPorts) / kPortStride);
  auto offset = (address - kPorts) % kPortStride;
  if (within(offset, kUnits - kPorts, kPortSize)) {
    writeUnit(Ports[number].unit, number, offset - (kUnits - kPorts), value);
  } else {
    writePort(Ports[number], number, offset, value);
  }
}
} // namespace desktop::macmodel

/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the SSD
 *   Desktop Tools
 **********************************************************/
#include "storage.h"

#include "coprocessor.h"
#include "monitor.h"
#include "power.h"

namespace desktop::macmodel {
namespace {
// One processor at a time. Taken before the interrupt controller's.
Lock StorageLock;

constexpr uint64_t kController = 0x393cc0000;
constexpr uint64_t kControllerSize = 0x40000;
constexpr uint64_t kProcessor = 0x38f400000;
constexpr uint64_t kMailbox = 0x38f408000;
constexpr uint64_t kFilter = 0x393c50000;
constexpr uint64_t kWindow = 0x4000;
constexpr uint32_t kControllerLine = 0x64d;
constexpr uint32_t kMailboxLine = 0x430;

constexpr uint64_t kPage = 0x1000;
constexpr uint64_t kBlock = 0x1000;

Disk TheDisk;
uint64_t MemoryStart;
uint64_t MemorySize;

// Memory the device reaches, which has to be the kernel's. The disk's image is after it.
uint8_t *memoryAt(uint64_t address, uint64_t size) {
  if ((address < MemoryStart) || (size > MemorySize) ||
      (address - MemoryStart > MemorySize - size)) {
    fail("the SSD sent to memory that is not there, at", address);
  }
  return reinterpret_cast<uint8_t *>(address);
}

template <typename Value> Value &valueAt(uint64_t address) {
  return *reinterpret_cast<Value *>(memoryAt(address, sizeof(Value)));
}

/**********************************************************
 *   The filter
 **********************************************************/

constexpr uint32_t kRanges = 16;
uint32_t RangeAllowed[kRanges];
uint32_t RangeStart[kRanges];
uint32_t RangeSize[kRanges];

uint32_t &filterRegister(uint64_t offset) {
  auto index = (offset / 4) % kRanges;
  switch (offset / 0x40) {
  case 0:
    return RangeAllowed[index];
  case 1:
    return RangeStart[index];
  case 2:
    return RangeSize[index];
  default:
    fail("a register of the SSD's memory filter that is not modeled,", offset);
  }
}

// Memory the coprocessor itself uses, which the filter has to allow it.
uint8_t *allowedAt(uint64_t address, uint64_t size) {
  for (uint32_t index = 0; index < kRanges; ++index) {
    auto start = RangeStart[index] * kPage;
    auto length = RangeSize[index] * kPage;
    if (((RangeAllowed[index] & 0xff) == 0xff) && (address >= start) && (size <= length) &&
        (address - start <= length - size)) {
      return memoryAt(address, size);
    }
  }
  fail("the SSD's coprocessor given memory its filter does not allow, at", address);
}

/**********************************************************
 *   The controller
 **********************************************************/

struct Command {
  uint32_t dword0;
  uint32_t space;
  uint64_t reserved[2];
  uint64_t prp1;
  uint64_t prp2;
  uint32_t dword[6];
};
static_assert(sizeof(Command) == 64);

struct Completion {
  uint64_t result;
  uint32_t reserved;
  uint16_t identifier;
  uint16_t status;
};
static_assert(sizeof(Completion) == 16);

struct FilterEntry {
  uint8_t opcode;
  uint8_t direction;
  uint8_t identifier;
  uint8_t reserved;
  uint32_t length;
  uint64_t reserved1[2];
  uint64_t prp1;
  uint64_t prp2;
  uint64_t reserved2[11];
};
static_assert(sizeof(FilterEntry) == 128);

constexpr uint32_t kMostEntries = 64;

struct Queue {
  uint64_t commands;
  uint64_t completions;
  uint64_t filter;
  uint32_t commandCount;
  uint32_t completionCount;
  uint32_t tail;
  uint32_t head;
  uint16_t phase;
  bool completes;
  bool takes;
};
Queue Queues[2];

// Whether each identifier is a command's that the filter has not been told is done with. Both
// queues share them.
bool Used[kMostEntries];

uint32_t Configuration;
uint32_t Status;
uint32_t AdminSizes;
uint32_t Linear;
uint32_t MostPending;
uint32_t FilterEntries;

constinit Coprocessor Processor(kMailboxLine, allowedAt, nullptr);

void updateController() {
  setLine(kControllerLine,
          (Queues[0].head != Queues[0].tail) || (Queues[1].head != Queues[1].tail));
}

void complete(Queue &queue, uint16_t identifier, uint16_t status) {
  auto next = (queue.tail + 1) % queue.completionCount;
  if (next == queue.head) {
    fail("no room for a completion of the SSD's, of command", identifier);
  }
  auto &entry = valueAt<Completion>(queue.completions + queue.tail * sizeof(Completion));
  entry.result = 0;
  entry.reserved = 0;
  entry.identifier = identifier;
  __atomic_store_n(&entry.status, static_cast<uint16_t>((status << 1) | queue.phase),
                   __ATOMIC_RELEASE);
  queue.tail = next;
  if (!next) {
    queue.phase ^= 1;
  }
  updateController();
}

// Calls `move` with each piece of the memory a command names, in order.
template <typename Move> void forEachPage(const Command &command, uint64_t size, Move &&move) {
  auto first = kPage - command.prp1 % kPage;
  first = (first < size) ? first : size;
  move(command.prp1, uint64_t{0}, first);
  auto listed = size - first > kPage;
  for (uint64_t done = first, index = 0; done < size; done += kPage, ++index) {
    auto page = listed ? valueAt<uint64_t>(command.prp2 + index * 8) : command.prp2;
    if (page % kPage) {
      fail("a command to the SSD whose memory does not start a page, at", page);
    }
    auto left = size - done;
    move(page, done, (left < kPage) ? left : kPage);
  }
}

void identify(const Command &command) {
  auto *page = memoryAt(command.prp1, kPage);
  clear(page, kPage);
  auto put32 = [&](uint32_t at, uint32_t value) {
    *reinterpret_cast<uint32_t *>(page + at) = value;
  };
  if ((command.dword[0] & 0xff) == 1) {
    for (uint32_t at = 4; at < 72; ++at) {
      page[at] = ' ';
    }
    copy(page + 4, "MODEL", 5);
    copy(page + 24, "APPLE SSD MODEL", 15);
    page[77] = 8;
    page[512] = 0x66;
    page[513] = 0x44;
    put32(516, 1);
    page[520] = 4;
    page[525] = 1;
  } else if (!(command.dword[0] & 0xff) && (command.space == 1)) {
    auto blocks = TheDisk.size / kBlock;
    copy(page, &blocks, sizeof(blocks));
    copy(page + 8, &blocks, sizeof(blocks));
    put32(128, 12u << 16);
  } else {
    fail("the SSD asked to identify what it cannot,", command.dword[0]);
  }
}

// Carries out a command for the disk or its health, or stops the run for one the driver has no
// business sending.
uint16_t runAdmin(const Command &command) {
  auto &transfers = Queues[1];
  auto count = (command.dword[0] >> 16) + 1;
  auto which = command.dword[0] & 0xffff;
  switch (command.dword0 & 0xff) {
  case 0x06:
    identify(command);
    return 0;
  case 0x02: {
    if ((command.dword[0] & 0xff) != 2) {
      break;
    }
    auto *page = memoryAt(command.prp1, 512);
    clear(page, 512);
    page[1] = (273 + 35) & 0xff;
    page[2] = (273 + 35) >> 8;
    page[128] = 100;
    return 0;
  }
  case 0x05:
    if ((which != 1) || transfers.completes || (count > kMostEntries) || !(command.dword[1] & 1)) {
      break;
    }
    transfers.completions = command.prp1;
    transfers.completionCount = count;
    transfers.tail = transfers.head = 0;
    transfers.phase = 1;
    transfers.completes = true;
    return 0;
  case 0x01:
    if ((which != 1) || !transfers.completes || transfers.takes || (count > kMostEntries) ||
        !(command.dword[1] & 1) || ((command.dword[1] >> 16) != 1)) {
      break;
    }
    transfers.commands = command.prp1;
    transfers.commandCount = count;
    transfers.takes = true;
    return 0;
  case 0x00:
    if ((which != 1) || !transfers.takes) {
      break;
    }
    transfers.takes = false;
    return 0;
  case 0x04:
    if ((which != 1) || !transfers.completes || transfers.takes) {
      break;
    }
    transfers.completes = false;
    return 0;
  default:
    break;
  }
  fail("a command to the SSD that it is not to be sent,", command.dword0 & 0xff);
}

uint16_t runTransfer(const Command &command) {
  auto opcode = command.dword0 & 0xff;
  if (!opcode) {
    return 0;
  }
  if (((opcode != 1) && (opcode != 2)) || (command.space != 1)) {
    fail("a command to the SSD that it is not to be sent,", opcode);
  }

  auto block = command.dword[0] | (uint64_t{command.dword[1]} << 32);
  auto count = uint64_t{command.dword[2] & 0xffff} + 1;
  auto blocks = TheDisk.size / kBlock;
  if ((block >= blocks) || (count > blocks - block)) {
    return 0x80;
  }
  auto writes = opcode == 1;
  if (writes && ((block < TheDisk.firstWritable) ||
                 (block + count > TheDisk.firstWritable + TheDisk.writable))) {
    fail("a write to a part of the SSD that is not DesktopOS's, at block", block);
  }
  auto *disk = reinterpret_cast<uint8_t *>(TheDisk.address + block * kBlock);
  forEachPage(command, count * kBlock, [&](uint64_t address, uint64_t at, uint64_t size) {
    auto *memory = memoryAt(address, size);
    writes ? copy(disk + at, memory, size) : copy(memory, disk + at, size);
  });
  return 0;
}

void take(uint32_t index, uint32_t identifier) {
  auto &queue = Queues[index];
  if (!(Status & 1) || !queue.takes || (identifier >= queue.commandCount)) {
    fail("a command to a queue of the SSD's that does not take it,", identifier);
  }
  if (Used[identifier]) {
    fail("a command to the SSD whose identifier is in use,", identifier);
  }

  Command command;
  copy(&command, memoryAt(queue.commands + identifier * sizeof(command), sizeof(command)),
       sizeof(command));
  FilterEntry entry;
  copy(&entry, memoryAt(queue.filter + identifier * sizeof(entry), sizeof(entry)), sizeof(entry));
  auto direction = !command.prp1 ? 0 : (command.dword0 & 1) ? 2 : 1;
  if (((command.dword0 >> 16) != identifier) || (entry.identifier != identifier) ||
      (entry.length != command.dword[2]) || (entry.prp1 != command.prp1) ||
      (entry.prp2 != command.prp2) || (entry.direction != direction)) {
    fail("a command to the SSD that its memory filter's entry does not match,", identifier);
  }

  Used[identifier] = true;
  auto status = index ? runTransfer(command) : runAdmin(command);
  complete(queue, static_cast<uint16_t>(identifier), status);
}

void configure(uint32_t value) {
  auto enable = value & 1;
  if (enable && !(Configuration & 1)) {
    if (!Linear || (FilterEntries != kMostEntries - 1) || !MostPending || !Queues[0].commands ||
        !Queues[0].completions || !Queues[0].filter || !Queues[1].filter ||
        (((value >> 16) & 0xf) != 6) || (((value >> 20) & 0xf) != 4) || (value & (3u << 14))) {
      fail("the SSD's controller enabled before it was set up, with", value);
    }
    Queues[0].commandCount = (AdminSizes & 0xfff) + 1;
    Queues[0].completionCount = ((AdminSizes >> 16) & 0xfff) + 1;
    Queues[0].tail = Queues[0].head = 0;
    Queues[0].phase = 1;
    Queues[0].takes = Queues[0].completes = true;
    Queues[1].takes = Queues[1].completes = false;
    Queues[1].tail = Queues[1].head = 0;
    for (auto &used : Used) {
      used = false;
    }
    Status = 1;
  } else if (!enable) {
    Queues[0].takes = Queues[0].completes = false;
    Queues[0].tail = Queues[0].head = Queues[1].tail = Queues[1].head = 0;
    Status = 0;
    updateController();
  }
  if (enable && ((value >> 14) & 3)) {
    if (Queues[1].takes || Queues[1].completes) {
      fail("the SSD's controller shut down with its queues in place, with", value);
    }
    Queues[0].takes = false;
    Status |= 2u << 2;
  }
  Configuration = value;
}

uint32_t readController(uint64_t offset) {
  constexpr uint64_t kCapabilities =
      (kMostEntries - 1) | (uint64_t{10} << 24) | (uint64_t{1} << 37);
  if (offset == 0x1300) {
    return Processor.awake() ? 0xde71ce55 : 0;
  }
  if (!Processor.awake()) {
    fail("the SSD's controller used before its coprocessor started, at", offset);
  }
  switch (offset) {
  case 0x00:
    return static_cast<uint32_t>(kCapabilities);
  case 0x04:
    return static_cast<uint32_t>(kCapabilities >> 32);
  case 0x08:
    return 0x10100;
  case 0x14:
    return Configuration;
  case 0x1c:
    return Status;
  case 0x28120:
    return 0;
  default:
    fail("a read of a register of the SSD's controller that is not modeled,", offset);
  }
}

void writeController(uint64_t offset, uint32_t value) {
  if (!Processor.awake()) {
    fail("the SSD's controller used before its coprocessor started, at", offset);
  }
  auto half = [&](uint64_t &whole, bool high) {
    if (Status & 1) {
      fail("a queue of the SSD's moved while it is enabled, at", offset);
    }
    whole = high ? ((whole & 0xffffffff) | (uint64_t{value} << 32))
                 : ((whole & ~uint64_t{0xffffffff}) | value);
  };
  switch (offset) {
  case 0x14:
    configure(value);
    break;
  case 0x24:
    AdminSizes = value;
    break;
  case 0x28:
  case 0x2c:
    half(Queues[0].commands, offset & 4);
    break;
  case 0x30:
  case 0x34:
    half(Queues[0].completions, offset & 4);
    break;
  case 0x1004:
  case 0x100c: {
    auto &queue = Queues[offset == 0x100c];
    if (!queue.completes || (value >= queue.completionCount)) {
      fail("completions read from a queue of the SSD's that has none, to", value);
    }
    while (queue.head != value) {
      if (queue.head == queue.tail) {
        fail("completions of the SSD's read that have not arrived, to", value);
      }
      auto &entry = valueAt<Completion>(queue.completions + queue.head * sizeof(Completion));
      if (Used[entry.identifier]) {
        fail("the SSD's memory filter not told that it is done with command", entry.identifier);
      }
      queue.head = (queue.head + 1) % queue.completionCount;
    }
    updateController();
    break;
  }
  case 0x1210:
    MostPending = value;
    break;
  case 0x24908:
    Linear = value & 1;
    break;
  case 0x2490c:
    take(0, value);
    break;
  case 0x24910:
    take(1, value);
    break;
  case 0x28100:
    FilterEntries = value;
    break;
  case 0x28108:
  case 0x2810c:
    half(Queues[0].filter, offset & 4);
    break;
  case 0x28110:
  case 0x28114:
    half(Queues[1].filter, offset & 4);
    break;
  case 0x28118:
    if ((value >= kMostEntries) || !Used[value]) {
      fail("the SSD's memory filter told it is done with a command it does not have,", value);
    }
    Used[value] = false;
    break;
  default:
    fail("a write to a register of the SSD's controller that is not modeled,", offset);
  }
}

uint32_t readProcessor(uint64_t offset) {
  if (offset != 0x44) {
    fail("a register of the SSD's coprocessor that is not modeled,", offset);
  }
  return Processor.running() ? (1u << 4) : 0;
}

void writeProcessor(uint64_t offset, uint32_t value) {
  if (offset != 0x44) {
    fail("a register of the SSD's coprocessor that is not modeled,", offset);
  }
  Processor.run((value & (1u << 4)) != 0);
}

bool within(uint64_t address, uint64_t base, uint64_t size = kWindow) {
  return (address >= base) && (address < base + size);
}

} // namespace

void setDisk(const Disk &disk, uint64_t memoryStart, uint64_t memorySize) {
  TheDisk = disk;
  MemoryStart = memoryStart;
  MemorySize = memorySize;
}

bool isStorage(uint64_t address) {
  return TheDisk.size &&
         (within(address, kController, kControllerSize) || within(address, kProcessor) ||
          within(address, kMailbox) || within(address, kFilter));
}

uint64_t readStorage(uint64_t address, bool wide) {
  Region region(StorageLock);
  needPower(kSsd, address);
  checkMailWidth(address, kMailbox, wide);
  if (within(address, kController, kControllerSize)) {
    needPower(kSsdLink0, address);
    needPower(kSsdLink1, address);
    return readController(address - kController);
  }
  if (within(address, kProcessor)) {
    return readProcessor(address - kProcessor);
  }
  if (within(address, kFilter)) {
    return filterRegister(address - kFilter);
  }
  return Processor.readMailbox(address - kMailbox);
}

void writeStorage(uint64_t address, uint64_t value, bool wide) {
  Region region(StorageLock);
  needPower(kSsd, address);
  checkMailWidth(address, kMailbox, wide);
  if (within(address, kController, kControllerSize)) {
    needPower(kSsdLink0, address);
    needPower(kSsdLink1, address);
    writeController(address - kController, static_cast<uint32_t>(value));
  } else if (within(address, kProcessor)) {
    writeProcessor(address - kProcessor, static_cast<uint32_t>(value));
  } else if (within(address, kFilter)) {
    filterRegister(address - kFilter) = static_cast<uint32_t>(value);
  } else {
    Processor.writeMailbox(address - kMailbox, value);
  }
}

void resetStorage() {
  Region region(StorageLock);
  Processor.reset();
  Configuration = Status = AdminSizes = Linear = MostPending = FilterEntries = 0;
  for (auto &queue : Queues) {
    queue = {};
  }
  updateController();
}
} // namespace desktop::macmodel

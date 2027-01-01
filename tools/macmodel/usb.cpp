/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: a USB-C port
 *   Desktop Tools
 **********************************************************/
#include "usb.h"

#include "input.h"
#include "monitor.h"
#include "power.h"

namespace desktop::macmodel {
namespace {
// One processor at a time. Taken before the pin controllers' and the interrupt controller's. What
// the chip says changes without it.
Lock UsbLock;

uint32_t board32(uint64_t address) { return *reinterpret_cast<volatile uint32_t *>(address); }
uint8_t board8(uint64_t address) { return *reinterpret_cast<volatile uint8_t *>(address); }
void setBoard32(uint64_t address, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(address) = value;
}

bool within(uint64_t address, uint64_t base, uint64_t size) {
  return (address >= base) && (address < base + size);
}

/**********************************************************
 *   The port's chip
 *
 *   Each register is its length and then its bytes. It settles a connection by itself, and here is
 *   told what it settled. Of its registers only the two of its interrupts may be written: the
 * others are commands, some of which change the power on the port.
 **********************************************************/

constexpr uint8_t kChipAddress = 0x38;
constexpr uint8_t kEvents = 0x14;
constexpr uint8_t kEventMask = 0x16;
constexpr uint8_t kEventClear = 0x18;
constexpr uint8_t kPlugStatus = 0x1a;
constexpr uint8_t kDataStatus = 0x5f;
constexpr uint64_t kPlugEvent = 1u << 1;
constexpr uint64_t kStatusEvent = 1u << 8;
constexpr uint64_t kDataEvent = 1u << 10;

// As firmware leaves it: with interrupts on that nobody has taken, and a plug in.
struct Chip {
  uint64_t events = kPlugEvent;
  uint64_t mask = ~uint64_t{0};
  uint32_t status = 0x01;
  uint32_t data = 0x31;
};
constinit Chip Port;

uint64_t chipRegister(uint8_t number) {
  switch (number) {
  case kEvents:
    return __atomic_load_n(&Port.events, __ATOMIC_ACQUIRE);
  case kEventMask:
    return Port.mask;
  case kPlugStatus:
    return __atomic_load_n(&Port.status, __ATOMIC_ACQUIRE);
  case kDataStatus:
    return __atomic_load_n(&Port.data, __ATOMIC_ACQUIRE);
  default:
    fail("a register of the USB-C port's chip that is not to be read,", number);
  }
}

uint32_t registerLength(uint8_t number) {
  return ((number == kPlugStatus) || (number == kDataStatus)) ? 4 : 8;
}

void writeChip(const uint8_t *bytes, uint32_t length) {
  auto number = bytes[0];
  if ((number != kEventMask) && (number != kEventClear)) {
    fail("a register of the USB-C port's chip written,", number);
  }
  if ((length != 10) || (bytes[1] != 8)) {
    fail("a write to the USB-C port's chip of another length than its register's,", length);
  }
  uint64_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    value |= uint64_t{bytes[2 + i]} << (8 * i);
  }
  if (number == kEventMask) {
    __atomic_store_n(&Port.mask, value, __ATOMIC_RELEASE);
  } else {
    __atomic_fetch_and(&Port.events, ~value, __ATOMIC_ACQ_REL);
  }
}

/**********************************************************
 *   The I2C controller
 *
 *   What is sent is a byte with the start and stop around it, or how many bytes to read. A byte
 *   takes no time here.
 **********************************************************/

constexpr uint64_t kI2c = 0x39b040000;
constexpr uint32_t kI2cLine = 0x45f;
constexpr uint32_t kFirstI2cPin = 92;
constexpr uint32_t kLastI2cPin = 93;
constexpr uint32_t kStart = 1u << 8;
constexpr uint32_t kStop = 1u << 9;
constexpr uint32_t kRead = 1u << 10;
constexpr uint32_t kRefused = 1u << 21;
constexpr uint32_t kDone = 1u << 27;
constexpr uint32_t kFifo = 80;

struct I2c {
  uint32_t status = 0;
  uint32_t interrupts = 0;
  uint32_t control = 0;

  // The transfer under way: whether the chip answered to its address, what was written to it since,
  // and which of its registers that left selected.
  bool addressed = false;
  bool reading = false;
  uint8_t written[kFifo] = {};
  uint32_t writtenCount = 0;
  uint8_t selected = 0;
  uint8_t received[kFifo] = {};
  uint32_t first = 0;
  uint32_t count = 0;
};
constinit I2c Bus;

void updateBus() { setLine(kI2cLine, Bus.status & Bus.interrupts); }

void sendOnBus(uint32_t value) {
  for (auto pin = kFirstI2cPin; pin <= kLastI2cPin; ++pin) {
    if (functionOf(pin) != 1) {
      fail("I2C data sent without the controller's pin", pin);
    }
  }
  constexpr uint32_t kDivider = 0xff;
  constexpr uint32_t kFastest = 400000;
  if (!(Bus.control & kDivider) || (24000000 / 16 / (Bus.control & kDivider) > kFastest)) {
    fail("I2C data sent faster than the chip takes it, with control", Bus.control);
  }

  if (value & kStart) {
    Bus.addressed = ((value >> 1) & 0x7f) == kChipAddress;
    Bus.reading = value & 1;
    if (!Bus.addressed) {
      Bus.status |= kRefused;
    } else if (!Bus.reading) {
      Bus.writtenCount = 0;
    }
  } else if (value & kRead) {
    auto wanted = value & 0xff;
    if (!Bus.addressed || !Bus.reading || (wanted > kFifo)) {
      fail("an I2C read that was not begun, of", wanted);
    }
    auto length = registerLength(Bus.selected);
    auto contents = chipRegister(Bus.selected);
    for (uint32_t i = 0; i < wanted; ++i) {
      Bus.received[(Bus.first + Bus.count++) % kFifo] =
          !i ? static_cast<uint8_t>(length)
             : ((i <= length) ? static_cast<uint8_t>(contents >> (8 * (i - 1))) : 0);
    }
  } else if (Bus.addressed) {
    if (Bus.reading || (Bus.writtenCount == kFifo)) {
      fail("an I2C write with nowhere to go,", value);
    }
    Bus.written[Bus.writtenCount++] = static_cast<uint8_t>(value);
    Bus.selected = Bus.written[0];
  }

  if (value & kStop) {
    if (Bus.addressed && !Bus.reading && (Bus.writtenCount > 1)) {
      writeChip(Bus.written, Bus.writtenCount);
    }
    Bus.status |= kDone;
    Bus.addressed = false;
  }
}

uint32_t readBus(uint64_t offset) {
  constexpr uint32_t kEmpty = 1u << 8;
  switch (offset) {
  case 0x04: {
    if (!Bus.count) {
      return kEmpty;
    }
    auto value = Bus.received[Bus.first];
    Bus.first = (Bus.first + 1) % kFifo;
    --Bus.count;
    return value;
  }
  case 0x14:
    return Bus.status;
  case 0x18:
    return Bus.interrupts;
  case 0x1c:
    return Bus.control;
  case 0x28:
    return 7;
  default:
    fail("a read of an I2C register that is not modeled,", offset);
  }
}

void writeBus(uint64_t offset, uint32_t value) {
  constexpr uint32_t kClearReceived = 1u << 10;
  constexpr uint32_t kEnabled = 1u << 11;
  switch (offset) {
  case 0x00:
    if (!(Bus.control & kEnabled)) {
      fail("I2C data sent by a controller that is not enabled,", value);
    }
    sendOnBus(value);
    break;
  case 0x14:
    Bus.status &= ~value;
    break;
  case 0x18:
    Bus.interrupts = value;
    break;
  case 0x1c:
    Bus.control = value;
    if (value & kClearReceived) {
      Bus.count = 0;
    }
    break;
  default:
    fail("a write to an I2C register that is not modeled,", offset);
  }
  updateBus();
}

/**********************************************************
 *   The PHY and the USB controller
 *
 *   Most of their registers only keep what is written to them. What has rules of its own is the
 *   PHY's power, the pipe between the two and the controller's reset.
 **********************************************************/

constexpr uint64_t kUsb = 0x702280000;
constexpr uint64_t kUsbSize = 0xff00;
constexpr uint64_t kHostSize = 0x8000;
constexpr uint64_t kPhyCore = 0x703000000;
constexpr uint64_t kPhyCoreSize = 0x4c000;
constexpr uint64_t kPhyDisplay = 0x703050000;
constexpr uint64_t kPhyDisplaySize = 0x8000;
constexpr uint64_t kPhyFabric = 0x700000000;
constexpr uint64_t kPhyUsb2 = 0x702a90000;
constexpr uint64_t kPhyPipe = 0x702a84000;
constexpr uint64_t kSmallSize = 0x4000;

constexpr uint64_t kPhyPower = kPhyCore + 0x20000;
constexpr uint64_t kPhyPowerStatus = kPhyCore + 0x20004;
constexpr uint64_t kTestStatus = kPhyCore + 0x9c;
constexpr uint64_t kPipeSelect = kPhyPipe + 0x0c;
constexpr uint64_t kPipeLock = kPhyPipe + 0x10;
constexpr uint64_t kPipeLocked = kPhyPipe + 0x14;
constexpr uint64_t kControllerReset = kPhyPipe + 0x1c;
constexpr uint64_t kControl = kUsb + 0xc110;
constexpr uint64_t kIdentity = kUsb + 0xc120;
constexpr uint64_t kDeviceControl = kUsb + 0xc704;

constexpr uint32_t kPowerParts = 3;
constexpr uint32_t kPowerClamp = 1u << 2;
constexpr uint32_t kPowerBusResetOff = 1u << 3;
constexpr uint32_t kPowerResetOff = 1u << 4;

// Registers that were written, and their values. The rest read as zero.
struct Kept {
  uint64_t address;
  uint32_t value;
};
Kept Values[256];
uint32_t ValueCount;

Kept *keptAt(uint64_t address) {
  for (uint32_t i = 0; i < ValueCount; ++i) {
    if (Values[i].address == address) {
      return &Values[i];
    }
  }
  return nullptr;
}

uint32_t kept(uint64_t address) {
  auto found = keptAt(address);
  return found ? found->value : 0;
}

void keep(uint64_t address, uint32_t value) {
  auto found = keptAt(address);
  if (!found) {
    if (ValueCount == sizeof(Values) / sizeof(Values[0])) {
      fail("more registers of the USB-C port written than are kept, at", address);
    }
    found = &Values[ValueCount++];
    found->address = address;
  }
  found->value = value;
}

// The board's controller: its configuration, and the address it is given, at the end of the window
// the board's PCIe host has.
constexpr uint64_t kFunction = 0x3f0f8000;
constexpr uint64_t kFunctionSize = 0x1000;
constexpr uint32_t kHostAddress = 0x3efe0000;

bool held() { return !(kept(kControllerReset) & 1); }
bool hasPower() { return (kept(kPhyPower) & (kPowerParts | kPowerClamp)) == kPowerParts; }

// Stops the run unless the controller can answer, and as a host if that is what is asked.
void needController(uint64_t address, bool host) {
  if (held()) {
    fail("the USB controller used while it is in reset, at", address);
  }
  if (!hasPower() || !(kept(kPhyPower) & kPowerResetOff) || (kept(kPhyUsb2) != 2)) {
    fail("the USB controller used without its PHY, at", address);
  }
  constexpr uint32_t kRole = 3u << 12;
  constexpr uint32_t kHost = 1u << 12;
  if (host && ((kept(kControl) & kRole) != kHost)) {
    fail("the USB controller used as a host while it is not one, at", address);
  }
}

// A controller put into reset stops, and forgets everything.
void resetHost() {
  constexpr uint32_t kReset = 1u << 1;
  auto command = kHostAddress + board8(kHostAddress);
  setBoard32(command, kReset);
  while (board32(command) & kReset) {
  }
}

uint32_t readPort(uint64_t address) {
  if (address == kPhyPowerStatus) {
    return kept(kPhyPower) & kPowerParts;
  }
  if (address == kTestStatus) {
    return 1;
  }
  if (address == kPipeLocked) {
    return kept(kPipeLock) & 1;
  }
  if (within(address, kPhyCore, kPhyCoreSize) && (address < kPhyPower) && !hasPower() &&
      (address != kPhyCore + 0x7000)) {
    fail("the USB-C port's PHY used without its power, at", address);
  }
  if (within(address, kUsb, kUsbSize)) {
    needController(address, false);
    return (address == kIdentity) ? 0x33313830 : kept(address);
  }
  return kept(address);
}

void writePort(uint64_t address, uint32_t value) {
  if (address == kPhyPower) {
    auto was = kept(address);
    constexpr uint32_t kSmall = 1;
    constexpr uint32_t kBig = 2;
    if ((value & kBig) && !(value & kSmall)) {
      fail("the larger part of the PHY's power on without the smaller,", value);
    }
    if (!(value & kPowerClamp) && (was & kPowerClamp) && ((value & kPowerParts) != kPowerParts)) {
      fail("the PHY connected without its power,", value);
    }
    if ((value & kPowerResetOff) && (~value & (kPowerParts | kPowerBusResetOff))) {
      fail("the PHY let out of reset without its power,", value);
    }
  } else if (within(address, kPhyCore, kPhyCoreSize) && (address < kPhyPower)) {
    if (!hasPower() && (address != kPhyCore + 0x7000)) {
      fail("the USB-C port's PHY set up without its power, at", address);
    }
  } else if (address == kPipeSelect) {
    if (!held() && !(kept(kPipeLock) & 1)) {
      fail("the USB controller's pipe moved while it was not locked,", value);
    }
  } else if (address == kControllerReset) {
    auto was = held();
    keep(address, value);
    if (held() && !was) {
      resetHost();
      keep(kControl, 0);
    } else if (!held() && !hasPower()) {
      fail("the USB controller let out of reset without its PHY,", value);
    }
    return;
  } else if (within(address, kUsb, kUsbSize)) {
    needController(address, false);
    constexpr uint32_t kDeviceReset = 1u << 30;
    if (address == kDeviceControl) {
      value &= ~kDeviceReset;
    }
  }
  keep(address, value);
}
} // namespace

void initializeUsb() {
  constexpr uint32_t kHostIdentity = 0x000d1b36;
  if (board32(kFunction) != kHostIdentity) {
    return;
  }
  constexpr uint32_t kMemoryAndMaster = 6;
  setBoard32(kFunction + 0x10, kHostAddress);
  setBoard32(kFunction + 0x14, 0);
  setBoard32(kFunction + 0x04, kMemoryAndMaster);
}

bool isUsb(uint64_t address) {
  return within(address, kI2c, kSmallSize) || within(address, kUsb, kUsbSize) ||
         within(address, kPhyCore, kPhyCoreSize) || within(address, kPhyDisplay, kPhyDisplaySize) ||
         within(address, kPhyFabric, kSmallSize) || within(address, kPhyUsb2, kSmallSize) ||
         within(address, kPhyPipe, kSmallSize);
}

bool isUsbHost(uint64_t address) { return within(address, kUsb, kHostSize); }

uint32_t readUsb(uint64_t address, uint32_t size) {
  Region region(UsbLock);
  if (within(address, kI2c, kSmallSize)) {
    needPower(kI2c0, address);
    return readBus(address - kI2c);
  }
  needPower(kPort0, address);
  if (isUsbHost(address)) {
    needController(address, true);
    auto board = kHostAddress + (address - kUsb);
    return (size == 1) ? board8(board) : board32(board);
  }
  return readPort(address);
}

void writeUsb(uint64_t address, uint32_t value) {
  if (within(address, kI2c, kSmallSize)) {
    {
      Region region(UsbLock);
      needPower(kI2c0, address);
      writeBus(address - kI2c, value);
    }
    pinChanged();
    return;
  }

  Region region(UsbLock);
  needPower(kPort0, address);
  if (isUsbHost(address)) {
    needController(address, true);
    setBoard32(kHostAddress + (address - kUsb), value);
  } else {
    writePort(address, value);
  }
}

bool isHiddenFunction(uint64_t address) { return within(address, kFunction, kFunctionSize); }

bool portInterrupts() {
  return __atomic_load_n(&Port.events, __ATOMIC_ACQUIRE) &
         __atomic_load_n(&Port.mask, __ATOMIC_ACQUIRE);
}

void changePlug(uint32_t status, uint32_t data) {
  // Without the lock, since the pin controllers' is held.
  auto oldStatus = __atomic_exchange_n(&Port.status, status, __ATOMIC_ACQ_REL);
  auto oldData = __atomic_exchange_n(&Port.data, data, __ATOMIC_ACQ_REL);
  auto events = ((oldData != data) ? kDataEvent : 0) | ((oldStatus != status) ? kStatusEvent : 0) |
                (((oldStatus ^ status) & 1) ? kPlugEvent : 0);
  __atomic_fetch_or(&Port.events, events, __ATOMIC_ACQ_REL);
}
} // namespace desktop::macmodel
